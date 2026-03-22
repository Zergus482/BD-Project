#ifndef HANDLERS_H
#define HANDLERS_H

#include <stddef.h>

/* One-line JSON request -> one-line JSON response */
void handle_request(const char *json_line, char *response, size_t response_cap);

#endif
