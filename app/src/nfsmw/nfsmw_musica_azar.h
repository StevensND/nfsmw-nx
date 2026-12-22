// The songs in random order, the player's own and the game's. A queue of rounds: each round plays every song once, shuffled, and the first ones
// of a round are not the last ones of the round before. The queue runs ahead of the song that plays, so that the window of
// nfsmw_musica_propia.cpp prepares the next two. No lock here: the caller holds the songs' mutex.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace nfsmw::musica {

class ColaAzar {
 public:
  explicit ColaAzar(uint32_t semilla) : azar_(semilla) {}

  // Starts again; `sonando` (or -1) will not be among the first.
  void Reiniciar(int sonando) {
    cola_.clear();
    pos_ = 0;
    conocidas_ = 0;
    if (sonando >= 0) {
      cola_.push_back(sonando);
      pos_ = 1;
    }
  }

  // Takes the unusable songs out of what is left, spreads the new ones and adds rounds until two are ahead.
  template <typename Usable>
  void Ajustar(int n, const Usable& usable) {
    cola_.erase(std::remove_if(cola_.begin() + std::ptrdiff_t(pos_), cola_.end(), [&](int i) { return i >= n || !usable(i); }),
                cola_.end());
    std::vector<int> buenas;
    for (int i = 0; i < n; ++i) {
      if (usable(i)) buenas.push_back(i);
    }
    if (pos_ < cola_.size()) {
      for (int i = conocidas_; i < n; ++i) {  // the new ones, after the two being prepared
        if (!usable(i)) continue;
        const size_t desde = std::min(pos_ + 2, cola_.size());
        const size_t hasta = std::max(desde, std::min(pos_ + buenas.size(), cola_.size()));
        cola_.insert(cola_.begin() + std::ptrdiff_t(desde + Hasta(hasta - desde + 1)), i);
      }
    }
    conocidas_ = n;
    while (!buenas.empty() && cola_.size() < pos_ + 2 * buenas.size()) MeterVuelta(buenas);
    if (pos_ > kGuardadas) {
      cola_.erase(cola_.begin(), cola_.begin() + std::ptrdiff_t(pos_ - kGuardadas));
      pos_ = kGuardadas;
    }
  }

  int Quedan() const { return int(cola_.size() - pos_); }
  int En(int k) const { return cola_[pos_ + size_t(k)]; }

  // `indice` is about to play: the ones it skipped (not prepared yet) are still next.
  void Elegida(int indice) {
    const auto aqui = cola_.begin() + std::ptrdiff_t(pos_);
    const auto e = std::find(aqui, cola_.end(), indice);
    if (e == cola_.end()) return;
    std::rotate(aqui, e, e + 1);
    ++pos_;
  }

  // Previous song: `indice` plays again and the same ones follow it as before.
  void Volver(int indice) {
    for (size_t p = pos_; p-- > 0;) {
      if (cola_[p] == indice) {
        pos_ = p + 1;
        return;
      }
    }
  }

 private:
  static constexpr size_t kGuardadas = 64;  // as the previous-song history

  size_t Hasta(size_t n) { return size_t(azar_()) % n; }

  void MeterVuelta(std::vector<int> v) {
    for (size_t i = v.size(); i > 1; --i) std::swap(v[i - 1], v[Hasta(i)]);
    const size_t d = v.size() >= 4 ? 2 : 1;  // how many of the last round's end cannot open this one
    const auto reciente = [&](int c) {
      for (size_t k = 1; k <= d && k <= cola_.size(); ++k) {
        if (cola_[cola_.size() - k] == c) return true;
      }
      return false;
    };
    for (size_t i = 0; i < d && i < v.size(); ++i) {
      if (!reciente(v[i])) continue;
      for (size_t j = d; j < v.size(); ++j) {
        if (!reciente(v[j])) {
          std::swap(v[i], v[j]);
          break;
        }
      }
    }
    cola_.insert(cola_.end(), v.begin(), v.end());
  }

  std::vector<int> cola_;
  size_t pos_ = 0;
  int conocidas_ = 0;
  std::mt19937 azar_;
};

// Alphabetical order by the title the notice shows (Latin-1): no case, no accents, no leading punctuation.
inline std::string ClaveTitulo(const std::string& titulo) {
  static constexpr char kSinAcento[] = "aaaaaaaceeeeiiiidnooooo ouuuuypsaaaaaaaceeeeiiiidnooooo ouuuuypy";
  std::string k;
  for (const char ch : titulo) {
    uint8_t b = uint8_t(ch);
    if (b >= 0xC0) b = uint8_t(kSinAcento[b - 0xC0]);
    if (b >= 'A' && b <= 'Z') b = uint8_t(b + 32);
    if (k.empty() && !((b >= 'a' && b <= 'z') || (b >= '0' && b <= '9'))) continue;
    k.push_back(char(b));
  }
  return k;
}

// A song in that order; with the same title, the player's own first and then by number.
struct Puesto {
  std::string clave;
  bool juego = false;
  int indice = -1;
  bool operator<(const Puesto& o) const {
    if (clave != o.clave) return clave < o.clave;
    if (juego != o.juego) return !juego;
    return indice < o.indice;
  }
};

// true if, going on from `ultima` and starting again after the end, `a` comes before `b`.
inline bool VaAntes(const Puesto& a, const Puesto& b, const Puesto* ultima) {
  if (ultima) {
    const bool a_despues = *ultima < a, b_despues = *ultima < b;
    if (a_despues != b_despues) return a_despues;
  }
  return a < b;
}

}  // namespace nfsmw::musica
