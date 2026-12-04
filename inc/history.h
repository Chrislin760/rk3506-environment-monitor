#ifndef HISTORY_H
#define HISTORY_H

/* A NULL path disables recording. Open and close on the application thread. */
int history_open(const char *path);
void history_close(void);
void history_sample(int temperature_c, int humidity_pct);

/* Source and action are string literals. Value is the original command value. */
void history_operation(const char *source, const char *action, int value);

#endif
