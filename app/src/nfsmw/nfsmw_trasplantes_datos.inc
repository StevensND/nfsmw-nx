// The other editions' own code (docs/editions.md): the data only the edition has. nfsmw_ediciones.cpp includes it.
// Generated: do not edit by hand. Variant: 1 + the recipe's position in kRecetas (0 = the Spanish layout, without
// transplants).

constexpr DatoPropio kDatosPropios[] = {
    {1, 0x82CA1450, 0x82086ED8, 0xC},  // PAL ingles
    {2, 0x82CA3E60, 0x82086ED8, 0xC},  // USA
    {2, 0x82CA3E50, 0x82086EF0, 0x8},  // USA
    {3, 0x82CAB720, 0x82086F34, 0x4},  // Japonesa
    {4, 0x82CB30A0, 0x82086F54, 0x8},  // Coreana
    {5, 0x82CBAC50, 0x82086F64, 0x4},  // China tradicional
};

// The return addresses of the transplanted functions equivalent to those the hooks look at.
constexpr Vuelta kVueltas[] = {
    {4, 0x823B4A40, 0x82CAD890},  // Coreana
    {5, 0x823B4A40, 0x82CB5440},  // China tradicional
};
