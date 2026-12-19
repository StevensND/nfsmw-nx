// nfsmw - deko3d renderer: the shader compile worker. See nfsmw_dk_compilador.h.

#include "nfsmw_dk_compilador.h"

#include "nfsmw_dk_nucleo.h"
#include "uam_api.h"

#include <rex/cvar.h>
#include <switch.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <future>
#include <mutex>

/*
 * (From SwitchWakerHD.) What is compiled in the background (variants the draw does not wait for) rests after each
 * shader as long as it took to compile it, so it takes at most half a core. This thread runs at 0x3B, the priority
 * of the game's threads and of its audio server: without a rest it took CPU from them while it compiled. What is
 * urgent (what the ring waits for) goes to the front of the queue and cuts the rest.
 */
REXCVAR_DEFINE_BOOL(nfsmw_dk_compilar_descanso, true, "NFSMW",
                    "deko3d: lo que se compila en segundo plano descansa tras cada shader tanto como tardo (deja CPU "
                    "a los hilos del juego y al audio). false = sin descanso, como antes de la 233");

namespace nfsmw::deko {

namespace {
constexpr size_t kPila = 8u << 20;
constexpr int kPrioridad = 0x3B;

// A shader that uses what the game's do (a UBO, a texture, a dynamic loop), to know at start that uam works here.
constexpr char kAutoprueba[] = R"(#version 460
layout(std140, binding = 0) uniform Bloque { vec4 v[4]; } b;
layout(binding = 0) uniform sampler2D t;
layout(location = 0) in vec4 entrada;
layout(location = 0) out vec4 salida;
void main() {
  vec4 r = texture(t, entrada.xy);
  for (int i = 0; i < int(b.v[0].x); ++i) r += b.v[1 + (i & 1)];
  salida = r * b.v[3];
}
)";
}  // namespace

struct Compilador::Datos {
  struct Tarea {
    bool vertices;
    std::string glsl;
    Hecho hecho;
    bool fondo = true;  // false = someone waits for the result (Compilar)
  };
  Thread hilo{};
  std::mutex candado;
  std::condition_variable hay_trabajo;
  std::deque<Tarea> cola;
  bool parar = false;
  uint32_t pendientes = 0;
  uint32_t urgentes = 0;  // tasks in the queue that someone waits for

  static void Bucle(void* yo) { static_cast<Datos*>(yo)->Trabajar(); }

  void Trabajar() {
    const uint64_t t0 = AhoraNs();
    uam::init(true);
    const uam::Result prueba = uam::compile(uam::Stage::Fragment, kAutoprueba);
    if (prueba.ok) {
      Registro("[dk] uam listo: autoprueba compilada en %.1f ms (%zu bytes de DKSH)", (AhoraNs() - t0) / 1e6,
               prueba.dksh.size());
    } else {
      Registro("[dk] uam: AUTOPRUEBA FALLIDA: %s", prueba.log.c_str());
    }
    VaciarRegistro();
    for (;;) {
      Tarea tarea;
      {
        std::unique_lock<std::mutex> cerrojo(candado);
        hay_trabajo.wait(cerrojo, [this] { return parar || !cola.empty(); });
        if (parar) {
          break;
        }
        tarea = std::move(cola.front());
        cola.pop_front();
        if (!tarea.fondo) {
          --urgentes;
        }
      }
      const uint64_t antes = AhoraNs();
      uam::Result r = uam::compile(tarea.vertices ? uam::Stage::Vertex : uam::Stage::Fragment, tarea.glsl.c_str());
      const uint64_t duracion = AhoraNs() - antes;
      tarea.hecho(Resultado{r.ok, std::move(r.dksh), std::move(r.log)});
      std::unique_lock<std::mutex> cerrojo(candado);
      --pendientes;
      // The rest of background work; it is cut if something urgent arrives or it has to stop.
      static const bool descanso = REXCVAR_GET(nfsmw_dk_compilar_descanso);
      if (tarea.fondo && descanso) {
        hay_trabajo.wait_for(cerrojo, std::chrono::nanoseconds(duracion),
                             [this] { return parar || urgentes > 0; });
      }
    }
    uam::shutdown();
  }
};

Compilador::Compilador() : datos_(std::make_unique<Datos>()) {
  if (R_FAILED(threadCreate(&datos_->hilo, Datos::Bucle, datos_.get(), nullptr, kPila, kPrioridad, -2)) ||
      R_FAILED(threadStart(&datos_->hilo))) {
    Fatal("[dk] no se pudo crear el hilo de compilacion de shaders (pila de 8 MiB, prioridad 0x%X)", kPrioridad);
  }
}

Compilador::~Compilador() {
  {
    std::lock_guard<std::mutex> cerrojo(datos_->candado);
    datos_->parar = true;
  }
  datos_->hay_trabajo.notify_all();
  threadWaitForExit(&datos_->hilo);
  threadClose(&datos_->hilo);
}

void Compilador::Encolar(bool vertices, std::string glsl, Hecho hecho) {
  {
    std::lock_guard<std::mutex> cerrojo(datos_->candado);
    datos_->cola.push_back({vertices, std::move(glsl), std::move(hecho)});
    ++datos_->pendientes;
  }
  datos_->hay_trabajo.notify_one();
}

Compilador::Resultado Compilador::Compilar(bool vertices, std::string glsl) {
  std::promise<Resultado> promesa;
  std::future<Resultado> futuro = promesa.get_future();
  {
    // Whoever waits goes before what is compiled in the background.
    std::lock_guard<std::mutex> cerrojo(datos_->candado);
    Datos::Tarea tarea{vertices, std::move(glsl), [&promesa](Resultado r) { promesa.set_value(std::move(r)); }, false};
    datos_->cola.push_front(std::move(tarea));
    ++datos_->pendientes;
    ++datos_->urgentes;
  }
  datos_->hay_trabajo.notify_one();
  return futuro.get();
}

uint32_t Compilador::Pendientes() const {
  std::lock_guard<std::mutex> cerrojo(datos_->candado);
  return datos_->pendientes;
}

}  // namespace nfsmw::deko
