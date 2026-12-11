#ifndef Z80SBC_IPV4_ADDRESS_H
#define Z80SBC_IPV4_ADDRESS_H

#include <stdbool.h>

/* Dotted-quad unicast IPv4 host address, as typed in the setup shell. */
static inline bool z80_valid_ipv4(const char *address) {
  unsigned first = 0;
  for (unsigned part = 0; part < 4; ++part) {
    unsigned value = 0, digits = 0;
    while (*address >= '0' && *address <= '9') {
      value = value * 10 + (unsigned)(*address++ - '0');
      if (++digits > 3 || value > 255)
        return false;
    }
    if (!digits)
      return false;
    if (!part)
      first = value;
    if (part < 3 && *address++ != '.')
      return false;
  }
  return *address == '\0' && first > 0 && first < 224 && first != 127;
}

#endif
