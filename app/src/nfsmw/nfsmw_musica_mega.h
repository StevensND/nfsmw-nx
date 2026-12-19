// nfsmw - music from a MEGA folder shared by link.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace nfsmw::mega {

struct Fichero {
  std::string nombre;  // UTF-8, as in MEGA
  std::string handle;
  std::string padre;  // the folder that holds it
  std::array<uint8_t, 32> clave{};
  uint64_t bytes = 0;
};

struct Carpeta {
  std::string nombre, handle, padre;
};

// The console's sockets and curl (once only; nfsmw_actualizacion.cpp uses them too).
bool IniciarRed(std::string& error);

// Lists the link's folder (https://mega.nz/folder/<folder>#<key>) and its subfolders. Without signing in: the link
// carries the key. On the Switch only; on the PC it returns false.
bool Listar(const std::string& enlace, std::vector<Fichero>& ficheros, std::vector<Carpeta>& carpetas,
            std::string& error);

// The MP3 songs in the last folder read with Listar, or -1 if none has been read.
int Canciones();

// Downloads a file of the link's folder and decrypts it.
bool Bajar(const std::string& enlace, const Fichero& fichero, std::vector<uint8_t>& datos, std::string& error);

}  // namespace nfsmw::mega
