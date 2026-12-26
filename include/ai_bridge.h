#ifndef AI_BRIDGE_H
#define AI_BRIDGE_H

int ai_bridge_start(const char *project_root);

/* Sends a natural-language request and returns the raw JSON response.
   Caller must free the returned string. */
char *ai_bridge_request(const char *request);

void ai_bridge_stop(void);

#endif