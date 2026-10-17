#ifndef TABS_H
#define TABS_H

#include "common.h"

void tabs_init(void);
Tab *tabs_create(void);
void tabs_close(int index);

Tab *tabs_get(int index);
Tab *tabs_current(void);
void tabs_switch(int index);
int tabs_current_index(void);
int tabs_count(void);

void tabs_add_line(Tab *tab, const char *text);
void tabs_add_output(Tab *tab, const char *text);

#endif