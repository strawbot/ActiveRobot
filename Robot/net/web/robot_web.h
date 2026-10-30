// Robot/net/web/robot_web.h — the robot's web interface routes.
//
// Sits on Robot/net/http. A board that has a network link calls
// robot_web_init() once, then hands robot_web_routes() to
// http_server_set_routes():
//
//   GET /         the page (robot_page.html)
//   GET /model    JSON: the body model and where each limb is mounted
//   /fs...        file transfer, see robot_files.h
//   GET /events   server-sent events, one JSON object every
//                 ROBOT_WEB_EVENT_MS while a browser is connected:
//                   r, p   roll and pitch, tenths of a degree
//                   v      1 once the attitude estimate is valid
//                   t      1 if the body has tipped over
//                   g      model code (the page re-reads /model if it changes)
//                   m      24 muscle activations, percent, muscle 1 first
//
// The timer that feeds /events runs only while a client is connected.

#ifndef ROBOT_WEB_H
#define ROBOT_WEB_H

#include "http_server.h"

#define ROBOT_WEB_EVENT_MS  100

void robot_web_init(void);   // binds /events; call after http_server_init()

// The page: a complete HTTP response generated from robot_page.html by
// gen_page.py. The board's build runs the generator before compiling (see
// board-NanoR4/Scripts/gen_robot_page.py) and compiles its output.
extern const http_response_t robot_page_response;

extern const http_route_t robot_web_routes[];
extern const int          robot_web_route_count;

#endif // ROBOT_WEB_H
