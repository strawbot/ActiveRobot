// Robot/net/web/robot_files.h — file transfer between a web client and the
// nanofs volume (Robot/storage/fs), as HTTP stream routes.
//
//   GET    /fs          JSON listing:
//                         {"files":[{"name":"calib","size":79},...],
//                          "used":79,"total":6144,"free":6065,"max":32}
//                       free = total - used: what an upload can use, since an
//                       upload compacts the volume first when it has to.
//   GET    /fs/<name>   download (Content-Disposition: attachment)
//   PUT    /fs/<name>   upload; replaces the file. The old file stays intact
//                       until the whole body has arrived.
//   DELETE /fs/<name>   remove
//
// Names are 1-15 characters from A-Z a-z 0-9 . _ - (anything else is a 400).
// One transfer at a time: a second one gets 503. A store that cannot hold an
// upload answers 507, before any of the body is sent.
//
// A board that serves the web interface passes robot_files_routes to
// http_server_set_stream_routes() (robot_web_init() does this).

#ifndef ROBOT_FILES_H
#define ROBOT_FILES_H

#include "http_server.h"

extern const http_stream_route_t robot_files_routes[];
extern const int                 robot_files_route_count;

#endif // ROBOT_FILES_H
