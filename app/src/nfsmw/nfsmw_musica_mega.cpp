//nfsmw - music from a MEGA folder shared by link.
//
// The player uploads their songs to their MEGA account (free, 20 GB, end-to-end encrypted) and shares the folder with a
// link; the game downloads them when they enter the window (nfsmw_musica_propia.cpp) and they take no room on the SD
// card. Without signing in: the link carries the folder's key, which decrypts the files' keys and their names.
//   - List: POST https://g.api.mega.co.nz/cs?n=<folder> [{"a":"f","c":1,"ca":1,"r":1}]. Each node has "k"
//     ("<owner>:<encrypted key>", AES-ECB with the folder's key) and "a" (attributes, AES-CBC with a zero IV:
//     'MEGA{"n":"name"}'). A file's key is 32 bytes: AES = k[0..15] ^ k[16..31], nonce = k[16..23].
//   - Download: [{"a":"g","g":1,"ssl":2,"n":<file>}] gives the URL; the content is AES-CTR (nonce and block counter).
// The connection is devkitPro's curl, which uses the console's SSL service (its root certificates); the AES is libnx's
// (hardware accelerated).

#include "nfsmw_musica_mega.h"

#ifdef __SWITCH__
#include <switch.h>
#include <curl/curl.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <nlohmann/json.hpp>
#include <thread>

#include <rex/logging.h>
#endif

#include <atomic>

namespace nfsmw::mega {

namespace {
std::atomic<int> g_canciones{-1};
}
int Canciones() { return g_canciones.load(std::memory_order_relaxed); }

#ifdef __SWITCH__
namespace {

constexpr const char* kApi = "https://g.api.mega.co.nz/cs";
constexpr size_t kMaximoBytes = 64u * 1024 * 1024;

std::once_flag g_red;
bool g_red_ok = false;

bool Red(std::string& error) {
  std::call_once(g_red, [] {
    // With the network log already started, socketInitializeDefault only raises the use count.
    const Result r = socketInitializeDefault();
    const CURLcode c = curl_global_init(CURL_GLOBAL_DEFAULT);
    g_red_ok = R_SUCCEEDED(r) && c == CURLE_OK;
    if (!g_red_ok) REXLOG_WARN("[musica] MEGA: sin red (sockets 0x{:X}, curl {})", r, int(c));
  });
  if (!g_red_ok) error = "la red de la consola no arranca";
  return g_red_ok;
}

size_t Escribir(char* p, size_t tam, size_t n, void* usuario) {
  auto* out = static_cast<std::vector<uint8_t>*>(usuario);
  if (out->size() + tam * n > kMaximoBytes) return 0;  // cuts the download
  out->insert(out->end(), reinterpret_cast<uint8_t*>(p), reinterpret_cast<uint8_t*>(p) + tam * n);
  return tam * n;
}

bool Http(const std::string& url, const std::string* cuerpo, std::vector<uint8_t>& out, std::string& error) {
  if (!Red(error)) return false;
  CURL* c = curl_easy_init();
  if (!c) {
    error = "curl no arranca";
    return false;
  }
  curl_slist* cabeceras = nullptr;
  out.clear();
  curl_easy_setopt(c, CURLOPT_URL, url.c_str());
  curl_easy_setopt(c, CURLOPT_USERAGENT, "nfsmw-nx");
  curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
  curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1024L);  // less than 1 KB/s for 30 s: cut
  curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, Escribir);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &out);
  if (cuerpo) {
    cabeceras = curl_slist_append(cabeceras, "Content-Type: application/json");
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, cabeceras);
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, cuerpo->c_str());
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, long(cuerpo->size()));
  }
  const CURLcode r = curl_easy_perform(c);
  long codigo = 0;
  curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &codigo);
  curl_slist_free_all(cabeceras);
  curl_easy_cleanup(c);
  if (r != CURLE_OK) {
    error = std::string("conexion: ") + curl_easy_strerror(r);
    return false;
  }
  if (codigo != 200) {
    error = "el servidor responde " + std::to_string(codigo);
    return false;
  }
  return true;
}

std::vector<uint8_t> Base64(std::string s) {
  std::vector<uint8_t> out;
  uint32_t acumulado = 0;
  int bits = 0;
  for (char ch : s) {
    int v;
    if (ch >= 'A' && ch <= 'Z') v = ch - 'A';
    else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + 26;
    else if (ch >= '0' && ch <= '9') v = ch - '0' + 52;
    else if (ch == '-' || ch == '+') v = 62;
    else if (ch == '_' || ch == '/') v = 63;
    else continue;  // '=', ',' and the rest
    acumulado = (acumulado << 6) | uint32_t(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(uint8_t(acumulado >> bits));
    }
  }
  return out;
}

// The folder and its key, from https://mega.nz/folder/<folder>#<key> or the old form https://mega.nz/#F!<f>!<k>.
bool Enlace(const std::string& enlace, std::string& carpeta, std::array<uint8_t, 16>& clave) {
  std::string c, k;
  const size_t f = enlace.find("/folder/");
  if (f != std::string::npos) {
    const size_t almohadilla = enlace.find('#', f);
    if (almohadilla == std::string::npos) return false;
    c = enlace.substr(f + 8, almohadilla - f - 8);
    k = enlace.substr(almohadilla + 1);
  } else {
    const size_t v = enlace.find("#F!");
    if (v == std::string::npos) return false;
    const size_t excl = enlace.find('!', v + 3);
    if (excl == std::string::npos) return false;
    c = enlace.substr(v + 3, excl - v - 3);
    k = enlace.substr(excl + 1);
  }
  const size_t fin = k.find_first_of("/?& \r\n");  // "#key/folder/subfolder" and leftovers
  if (fin != std::string::npos) k.resize(fin);
  const std::vector<uint8_t> b = Base64(k);
  if (c.empty() || b.size() != 16) return false;
  carpeta = c;
  std::memcpy(clave.data(), b.data(), 16);
  return true;
}

// A request to MEGA's API, tried again if it answers -3 (EAGAIN).
bool Api(const std::string& carpeta, const nlohmann::json& peticion, nlohmann::json& respuesta, std::string& error) {
  static std::atomic<uint32_t> secuencia{1};
  const std::string cuerpo = nlohmann::json::array({peticion}).dump();
  for (int intento = 0; intento < 4; ++intento) {
    const std::string url = std::string(kApi) + "?id=" + std::to_string(secuencia.fetch_add(1)) + "&n=" + carpeta;
    std::vector<uint8_t> datos;
    if (!Http(url, &cuerpo, datos, error)) return false;
    const auto j = nlohmann::json::parse(datos.begin(), datos.end(), nullptr, false);
    if (j.is_discarded()) {
      error = "respuesta de MEGA ilegible";
      return false;
    }
    const nlohmann::json& r = j.is_array() && !j.empty() ? j[0] : j;
    if (r.is_number_integer()) {
      const int codigo = r.get<int>();
      if (codigo == -3) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500 << intento));
        continue;
      }
      error = codigo == -9 ? "la carpeta no existe (enlace mal copiado o borrado)"
                           : "MEGA responde el error " + std::to_string(codigo);
      return false;
    }
    respuesta = r;
    return true;
  }
  error = "MEGA esta ocupado";
  return false;
}

std::string Atributos(const std::string& a, const uint8_t* clave16) {
  std::vector<uint8_t> cifrado = Base64(a);
  cifrado.resize(cifrado.size() / 16 * 16);
  if (cifrado.empty()) return {};
  std::vector<uint8_t> claro(cifrado.size());
  const uint8_t iv[16] = {};
  Aes128CbcContext ctx;
  aes128CbcContextCreate(&ctx, clave16, iv, false);
  aes128CbcDecrypt(&ctx, claro.data(), cifrado.data(), cifrado.size());
  std::string texto(claro.begin(), claro.end());
  while (!texto.empty() && texto.back() == '\0') texto.pop_back();
  if (texto.compare(0, 4, "MEGA") != 0) return {};
  const auto j = nlohmann::json::parse(texto.substr(4), nullptr, false);
  return j.is_object() && j.contains("n") && j["n"].is_string() ? j["n"].get<std::string>() : std::string();
}

void ClaveAes(const std::array<uint8_t, 32>& k, uint8_t* aes) {
  for (int i = 0; i < 16; ++i) aes[i] = k[size_t(i)] ^ k[size_t(i) + 16];
}

}  // namespace

bool Listar(const std::string& enlace, std::vector<Fichero>& ficheros, std::vector<Carpeta>& carpetas,
            std::string& error) {
  std::string carpeta;
  std::array<uint8_t, 16> clave_carpeta{};
  if (!Enlace(enlace, carpeta, clave_carpeta)) {
    error = "el enlace no es de una carpeta de MEGA (https://mega.nz/folder/...#...)";
    return false;
  }
  nlohmann::json r;
  if (!Api(carpeta, {{"a", "f"}, {"c", 1}, {"ca", 1}, {"r", 1}}, r, error)) return false;
  if (!r.contains("f") || !r["f"].is_array()) {
    error = "MEGA no devuelve la lista";
    return false;
  }
  Aes128Context ecb;
  aes128ContextCreate(&ecb, clave_carpeta.data(), false);
  for (const auto& n : r["f"]) {
    if (!n.is_object() || !n.contains("h") || !n.contains("t") || !n.contains("k") || !n.contains("a")) continue;
    const int tipo = n["t"].get<int>();
    if (tipo != 0 && tipo != 1) continue;  // 0 file, 1 folder
    // "owner:key[/other:key]". With files uploaded from MEGA's web site the first may be encrypted with the key of
    // the owner's account and not with the folder's. The valid one decrypts the attributes ("MEGA{...}").
    const std::string todas = n["k"].get<std::string>();
    const std::string a = n["a"].get<std::string>();
    std::vector<uint8_t> clave;
    std::string nombre;
    for (size_t inicio = 0; inicio <= todas.size() && nombre.empty();) {
      const size_t barra = std::min(todas.find('/', inicio), todas.size());
      const std::string k = todas.substr(inicio, barra - inicio);
      inicio = barra + 1;
      const size_t dos_puntos = k.find(':');
      clave = Base64(dos_puntos == std::string::npos ? k : k.substr(dos_puntos + 1));
      if (clave.size() != (tipo == 0 ? 32u : 16u)) continue;
      for (size_t i = 0; i < clave.size(); i += 16) aes128DecryptBlock(&ecb, &clave[i], &clave[i]);
      uint8_t aes[16];
      if (tipo == 0) {
        std::array<uint8_t, 32> k32{};
        std::memcpy(k32.data(), clave.data(), 32);
        ClaveAes(k32, aes);
      } else {
        std::memcpy(aes, clave.data(), 16);
      }
      nombre = Atributos(a, aes);
    }
    if (nombre.empty()) continue;
    if (tipo == 0) {
      Fichero f;
      std::memcpy(f.clave.data(), clave.data(), 32);
      f.nombre = nombre;
      f.handle = n["h"].get<std::string>();
      f.padre = n.value("p", std::string());
      f.bytes = n.value("s", uint64_t(0));
      ficheros.push_back(std::move(f));
    } else {
      Carpeta c;
      c.nombre = nombre;
      c.handle = n["h"].get<std::string>();
      c.padre = n.value("p", std::string());
      carpetas.push_back(std::move(c));
    }
  }
  int canciones = 0;
  for (const Fichero& f : ficheros) {
    const size_t n = f.nombre.size();
    canciones += n > 4 && f.nombre[n - 4] == '.' && (f.nombre[n - 3] | 32) == 'm' && (f.nombre[n - 2] | 32) == 'p' &&
                 f.nombre[n - 1] == '3';
  }
  g_canciones.store(canciones, std::memory_order_relaxed);
  return true;
}

bool Bajar(const std::string& enlace, const Fichero& fichero, std::vector<uint8_t>& datos, std::string& error) {
  std::string carpeta;
  std::array<uint8_t, 16> clave_carpeta{};
  if (!Enlace(enlace, carpeta, clave_carpeta)) {
    error = "enlace no valido";
    return false;
  }
  nlohmann::json r;
  if (!Api(carpeta, {{"a", "g"}, {"g", 1}, {"ssl", 2}, {"n", fichero.handle}}, r, error)) return false;
  if (!r.contains("g") || !r["g"].is_string()) {
    error = r.contains("e") ? "MEGA no deja bajarlo (error " + r["e"].dump() + "; quiza el limite de transferencia)"
                            : "MEGA no da la direccion de descarga";
    return false;
  }
  if (!Http(r["g"].get<std::string>(), nullptr, datos, error)) return false;
  if (fichero.bytes && datos.size() != fichero.bytes) {
    error = "descarga incompleta (" + std::to_string(datos.size()) + " de " + std::to_string(fichero.bytes) + " bytes)";
    return false;
  }
  uint8_t aes[16], contador[16] = {};
  ClaveAes(fichero.clave, aes);
  std::memcpy(contador, fichero.clave.data() + 16, 8);
  Aes128CtrContext ctr;
  aes128CtrContextCreate(&ctr, aes, contador);
  aes128CtrCrypt(&ctr, datos.data(), datos.data(), datos.size());
  return true;
}

#else

bool Listar(const std::string&, std::vector<Fichero>&, std::vector<Carpeta>&, std::string& error) {
  error = "solo en la Switch";
  return false;
}

bool Bajar(const std::string&, const Fichero&, std::vector<uint8_t>&, std::string& error) {
  error = "solo en la Switch";
  return false;
}

#endif

#ifdef __SWITCH__
bool IniciarRed(std::string& error) { return Red(error); }
#else
bool IniciarRed(std::string& error) {
  error = "solo en la consola";
  return false;
}
#endif

}  // namespace nfsmw::mega
