#ifndef EXPANDER_H
#define EXPANDER_H

#include "tabs.h"

void expand_and_substitute(Tab *tab, const char *input, char *output, size_t output_size);

#endif