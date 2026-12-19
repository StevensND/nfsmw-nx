// nfsmw - what the updater does with texts (nfsmw_actualizacion.h): merge the two tomls and compare versions.
#include "nfsmw_actualizacion.h"

#include <cstdlib>
#include <map>
#include <sstream>
#include <vector>

namespace nfsmw::actualizacion {
namespace {

std::string Recortar(const std::string& s) {
  const size_t a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return {};
  return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

struct Linea {
  std::string texto, clave, valor;  // empty key: a comment, a blank line...
};

// The keys at the top (before the first table) and, apart, the tables as they are.
void Leer(const std::string& texto, std::vector<Linea>& lineas, std::string& tablas) {
  std::istringstream in(texto);
  std::string l;
  bool en_tablas = false;
  while (std::getline(in, l)) {
    if (!l.empty() && l.back() == '\r') l.pop_back();
    const std::string r = Recortar(l);
    if (!r.empty() && r[0] == '[') en_tablas = true;
    if (en_tablas) {
      tablas += l + "\n";
      continue;
    }
    Linea x;
    x.texto = l;
    const size_t igual = r.find('=');
    if (!r.empty() && r[0] != '#' && igual != std::string::npos) {
      x.clave = Recortar(r.substr(0, igual));
      x.valor = Recortar(r.substr(igual + 1));
    }
    lineas.push_back(std::move(x));
  }
}

// The value without quotes, without its trailing comment and with numbers in one form ("0.06" and "0.060000").
std::string Normal(const std::string& v) {
  if (!v.empty() && (v[0] == '"' || v[0] == '\'')) {
    const size_t fin = v.find(v[0], 1);
    return "s" + v.substr(1, fin == std::string::npos ? std::string::npos : fin - 1);
  }
  const std::string sin = Recortar(v.substr(0, v.find('#')));
  char* fin = nullptr;
  const double n = std::strtod(sin.c_str(), &fin);
  if (!sin.empty() && fin && !*fin) {
    std::ostringstream o;
    o << "n" << n;
    return o.str();
  }
  return "x" + sin;
}

bool Partes(const std::string& v, int (&n)[3]) {
  const char* p = v.c_str();
  if (*p == 'v' || *p == 'V') ++p;
  for (int i = 0; i < 3; ++i) {
    if (*p < '0' || *p > '9') return false;
    char* fin = nullptr;
    const long x = std::strtol(p, &fin, 10);
    if (x > 100000) return false;
    n[i] = int(x);
    p = fin;
    if (i < 2) {
      if (*p == 0 && i == 1) {  // "1.2" is 1.2.0
        n[2] = 0;
        return true;
      }
      if (*p++ != '.') return false;
    }
  }
  return *p == 0;  // not "1.1.0-beta" nor anything after it
}

}  // namespace

bool VersionPosterior(const std::string& a, const std::string& b) {
  int x[3], y[3];
  if (!Partes(a, x) || !Partes(b, y)) return false;
  for (int i = 0; i < 3; ++i)
    if (x[i] != y[i]) return x[i] > y[i];
  return false;
}

std::string MezclarToml(const std::string& nuevo, const std::string& instalado, const std::string& referencia) {
  std::vector<Linea> n, i, r;
  std::string tn, ti, tr;
  Leer(nuevo, n, tn);
  Leer(instalado, i, ti);
  Leer(referencia, r, tr);
  std::map<std::string, std::string> vi, vr, vn;
  for (const Linea& x : i)
    if (!x.clave.empty()) vi[x.clave] = x.valor;
  for (const Linea& x : r)
    if (!x.clave.empty()) vr[x.clave] = x.valor;
  for (const Linea& x : n)
    if (!x.clave.empty()) vn[x.clave] = x.valor;
  // What the player has that differs from how their version shipped (or that did not come with it) is theirs.
  auto suyo = [&](const std::string& clave) {
    const auto a = vi.find(clave);
    if (a == vi.end()) return false;
    const auto b = vr.find(clave);
    return b == vr.end() || Normal(a->second) != Normal(b->second);
  };
  std::string out;
  for (const Linea& x : n) {
    if (x.clave.empty()) {
      out += x.texto + "\n";
    } else if (suyo(x.clave)) {
      out += x.clave + " = " + vi[x.clave] + "\n";
    } else {
      // The menu removes the line when the player goes back to the factory value: if the new version ships the same
      // as theirs did, it stays removed.
      const auto b = vr.find(x.clave);
      if (!vi.count(x.clave) && b != vr.end() && Normal(b->second) == Normal(x.valor)) continue;
      out += x.texto + "\n";
    }
  }
  for (const Linea& x : i)
    if (!x.clave.empty() && !vn.count(x.clave) && suyo(x.clave)) out += x.clave + " = " + x.valor + "\n";
  out += ti.empty() ? tn : ti;  // the player's controllers (input_p1...)
  return out;
}

}  // namespace nfsmw::actualizacion
