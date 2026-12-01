/**
 *  Copyright (C) 2011-2012  Juho Vähä-Herttua
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2.1 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *===================================================================
 * modified by fduncanh 2022-2026
 */

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#ifndef WIN32
#include <fcntl.h>
#endif

#include "httpd.h"
#include "netutils.h"
#include "http_request.h"
#include "compat.h"
#include "logger.h"
#include "utils.h"

static const char *typename[] = {
    [CONNECTION_TYPE_UNKNOWN] = "Unknown",
    [CONNECTION_TYPE_RAOP]    = "RAOP",
    [CONNECTION_TYPE_AIRPLAY] = "AirPlay",
    [CONNECTION_TYPE_EVENT]   = "EVENT (reverse HTTP)",
    [CONNECTION_TYPE_HLS]     = "HLS",
    [CONNECTION_TYPE_DIRECT_EVENT] = "classic media events"
};

struct http_connection_s {
    int connected;
    int socket_fd;
    void *user_data;
    connection_type_t type;
    http_request_t *request;
    int pending_remove;
    bool awaiting_reverse_reply;
    char reverse_out[2048];
    size_t reverse_sent, reverse_size;
    time_t last_active;
};
typedef struct http_connection_s http_connection_t;

struct httpd_s {
    logger_t *logger;
    httpd_callbacks_t callbacks;
    int max_connections;
    int open_connections;
    http_connection_t *connections;
    char nohold;

    /* These variables only edited mutex locked */
    int running;
    int joined;
    thread_handle_t thread;
    mutex_handle_t run_mutex;

    /* Server fds for accepting connections */
    int server_fd4;
    int server_fd6;
#ifndef WIN32
    int stop_pipe[2];
#endif
};

#ifndef WIN32
static void close_stop_pipe(httpd_t *httpd) {
    if (httpd->stop_pipe[0] >= 0) {
        close(httpd->stop_pipe[0]);
        close(httpd->stop_pipe[1]);
        httpd->stop_pipe[0] = httpd->stop_pipe[1] = -1;
    }
}
#endif

const char *
httpd_get_connection_typename (connection_type_t type) {
  return typename[type];
}

int
httpd_get_connection_socket (httpd_t *httpd, void *user_data) {
    for (int i = 0; i < httpd->max_connections; i++) {
        http_connection_t *connection = &httpd->connections[i];
	if (!connection->connected) {
            continue;
        }
        if (connection->user_data == user_data) {
            return connection->socket_fd;
        }
    }
    return -1;
}

int
httpd_set_connection_type (httpd_t *httpd, void *user_data, connection_type_t type) {
    for (int i = 0; i < httpd->max_connections; i++) {
        http_connection_t *connection = &httpd->connections[i];
	if (!connection->connected) {
            continue;
        }
        if (connection->user_data == user_data) {
            connection->type = type;
            return i;
        }
    }
    return -1;
}
  
int
httpd_count_connection_type (httpd_t *httpd, connection_type_t type) {
    int count = 0;
    for (int i = 0; i < httpd->max_connections; i++) {
        http_connection_t *connection = &httpd->connections[i];
        if (!connection->connected) {
            continue;
        }
        if (connection->type == type) {
            count++;
        }
    }
    return count;
}

int
httpd_get_connection_socket_by_type (httpd_t *httpd, connection_type_t type, int instance){
    int count = 0;
    for (int i = 0; i < httpd->max_connections; i++) {
        http_connection_t *connection = &httpd->connections[i];
        if (!connection->connected) {
            continue;
        }
        if (connection->type == type) {
            count++;
            if (count == instance) {
                return connection->socket_fd;
            }
        }
    }
    return 0;
}

void *
httpd_get_connection_by_type (httpd_t *httpd, connection_type_t type, int instance){
    int count = 0;
    for (int i = 0; i < httpd->max_connections; i++) {
        http_connection_t *connection = &httpd->connections[i];
        if (!connection->connected) {
            continue;
        }
        if (connection->type == type) {
            count++;
            if (count == instance) {
                return connection->user_data;
            }
        }
    }
    return NULL;
}

#define MAX_CONNECTIONS 12  /* value used in AppleTV 3*/
httpd_t *
httpd_init(logger_t *logger, httpd_callbacks_t *callbacks, int nohold)
{
    httpd_t *httpd;
    assert(logger);
    assert(callbacks);

    /* Allocate the httpd_t structure */
    httpd = calloc(1, sizeof(httpd_t));
    if (!httpd) {
        return NULL;
    }

    httpd->nohold = (nohold ? 1 : 0);
    httpd->max_connections = MAX_CONNECTIONS;  
    httpd->connections = calloc(httpd->max_connections, sizeof(http_connection_t));
    if (!httpd->connections) {
        free(httpd);
        return NULL;
    }
    for (int i = 0; i < httpd->max_connections; i++) {
        httpd->connections[i].connected = 0;
        httpd->connections[i].socket_fd = -1;
        httpd->connections[i].user_data = NULL;
        httpd->connections[i].type = CONNECTION_TYPE_UNKNOWN;
        httpd->connections[i].request = NULL;
        httpd->connections[i].pending_remove = 0;
        httpd->connections[i].last_active = time(NULL);
    }

    /* Use the logger provided */
    httpd->logger = logger;

    /* Save callback pointers */
    memcpy(&httpd->callbacks, callbacks, sizeof(httpd_callbacks_t));

    /* Initial status joined */
    httpd->running = 0;
    httpd->joined = 1;
    MUTEX_CREATE(httpd->run_mutex);
    return httpd;
}

void
httpd_destroy(httpd_t *httpd)
{
    if (httpd) {
        httpd_stop(httpd);
	MUTEX_DESTROY(httpd->run_mutex);
        free(httpd->connections);
        free(httpd);
    }
}

static void
httpd_remove_connection(httpd_t *httpd, http_connection_t *connection, int sock_err)
{
    int socket_fd = connection->socket_fd;
    if (sock_err) {
        logger_log(httpd->logger, LOGGER_ERR, "httpd: recv error %d on socket %d: %s",
                   sock_err, socket_fd, SOCKET_ERROR_STRING(sock_err));
    }
    if (connection->pending_remove) {
        logger_log(httpd->logger, LOGGER_DEBUG, "connection removal was requested");
        connection->pending_remove = 0;
    }
    if (connection->request) {
        http_request_destroy(connection->request);
        connection->request = NULL;
    }
    logger_log(httpd->logger, LOGGER_DEBUG, "removing connection type %s socket %d conn %p", typename[connection->type],
               socket_fd, connection->user_data);
    if (connection->user_data) {
        httpd->callbacks.conn_destroy(connection->user_data);
        connection->user_data = NULL;
    }
    if (socket_fd != -1) {
        if (!sock_err) {
            shutdown(socket_fd, SHUT_WR);
        }
        int ret = CLOSESOCKET(socket_fd);
        connection->socket_fd = -1;
        if (ret == -1) {
            logger_log(httpd->logger, LOGGER_ERR, "httpd error in CLOSESOCKET: %d %s", errno, SOCKET_ERROR_STRING(errno));
        } else {
            logger_log(httpd->logger, LOGGER_INFO, "Connection closed on socket %d", socket_fd);
        }
    }
    if (connection->connected) {
        connection->connected = 0;
        httpd->open_connections--;
    }
    connection->type = CONNECTION_TYPE_UNKNOWN;
}

static int
httpd_add_connection(httpd_t *httpd, int fd, unsigned char *local, int local_len, unsigned char *remote,
                     int remote_len, unsigned int zone_id)
{
    void *user_data;
    int i;

    for (i=0; i<httpd->max_connections; i++) {
        if (!httpd->connections[i].connected) {
            break;
        }
    }
    if (i == httpd->max_connections) {
        /* This code should never be reached, we do not select server_fds when full */
        logger_log(httpd->logger, LOGGER_INFO, "Max connections reached");
        return -1;
    }
    user_data = httpd->callbacks.conn_init(httpd->callbacks.opaque, local, local_len, remote, remote_len, zone_id);
    if (!user_data) {
        logger_log(httpd->logger, LOGGER_ERR, "Error initializing HTTP request handler");
        return -1;
    }

    httpd->open_connections++;
    httpd->connections[i].socket_fd = fd;
    httpd->connections[i].connected = 1;
    httpd->connections[i].user_data = user_data;
    httpd->connections[i].pending_remove = 0;
    httpd->connections[i].awaiting_reverse_reply = false;
    httpd->connections[i].reverse_size = httpd->connections[i].reverse_sent = 0;
    httpd->connections[i].type = CONNECTION_TYPE_UNKNOWN;   //should not be necessary ...
    httpd->connections[i].last_active = time(NULL);
    return 0;
}

static int
httpd_accept_connection(httpd_t *httpd, int server_fd, int is_ipv6)
{
    struct sockaddr_storage remote_saddr;
    socklen_t remote_saddrlen;
    struct sockaddr_storage local_saddr;
    socklen_t local_saddrlen;
    unsigned char *local, *remote;
    unsigned short port;
    unsigned int local_zone_id, remote_zone_id;
    int local_len, remote_len;
    int ret, fd;

    remote_saddrlen = sizeof(remote_saddr);
    fd = accept(server_fd, (struct sockaddr *)&remote_saddr, &remote_saddrlen);
    if (fd == -1) {
        /* FIXME: Error happened */
        int sock_err = SOCKET_GET_ERROR();
        logger_log(httpd->logger, LOGGER_ERR, "httpd: error in accept: %d %s",
                   sock_err, SOCKET_ERROR_STRING(sock_err));
        return -1;
    }

    local_saddrlen = sizeof(local_saddr);
    ret = getsockname(fd, (struct sockaddr *)&local_saddr, &local_saddrlen);
    if (ret == -1) {
        shutdown(fd, SHUT_RDWR);
        CLOSESOCKET(fd);
        return 0;
    }

    local = netutils_get_address(&local_saddr, &local_len, &local_zone_id, &port);   
    logger_log(httpd->logger, LOGGER_INFO, "Accepted %s client on socket %d, port %u",
               (is_ipv6 ? "IPv6"  : "IPv4"), fd, port);
    remote = netutils_get_address(&remote_saddr, &remote_len, &remote_zone_id, NULL);

    // is it correct that ipv6 link-local local and remote zone id should be the same, as asserted below? 
    if (local_zone_id != remote_zone_id) {
        logger_log(httpd->logger, LOGGER_INFO, "ipv6 zone_id mismatch: local_zone_id = %u, remote_zone_id = %u",
		   local_zone_id, remote_zone_id);
    }      
    assert (local_zone_id == remote_zone_id);

    ret = httpd_add_connection(httpd, fd, local, local_len, remote, remote_len, local_zone_id);
    if (ret == -1) {
        shutdown(fd, SHUT_RDWR);
        CLOSESOCKET(fd);
        return 0;
    }
    return 1;
}

bool
httpd_nohold(httpd_t *httpd) {
    return (httpd->nohold ? true: false);
}

void
httpd_remove_known_connections(httpd_t *httpd) {
    for (int i = 0; i < httpd->max_connections; i++) {
        http_connection_t *connection = &httpd->connections[i];
        if (!connection->connected || connection->type == CONNECTION_TYPE_UNKNOWN) {
            continue;
        }
        connection->pending_remove = 1;
    }
}

void
httpd_remove_connections_by_type(httpd_t *httpd, connection_type_t type) {
    for (int i = 0; i < httpd->max_connections; i++) {
        http_connection_t *connection = &httpd->connections[i];
        if (!connection->connected || connection->type != type) {
            continue;
        }
        connection->pending_remove = 1;
    }
}

static THREAD_RETVAL
httpd_thread(void *arg)
{
    httpd_t *httpd = arg;
    char buffer[1024];
    int timeout_limit = 60; //drop connection after 60 secs of silence

    bool logger_debug = (logger_get_level(httpd->logger) >= LOGGER_DEBUG);
    assert(httpd);

    while (1) {
        fd_set rfds, wfds;
        struct timeval tv;
        int nfds = 0;
        int nfds_set = 0;
        time_t now = time(NULL);

        MUTEX_LOCK(httpd->run_mutex);
        if (!httpd->running) {
            MUTEX_UNLOCK(httpd->run_mutex);
            break;
        }
        MUTEX_UNLOCK(httpd->run_mutex);

        /* Periodically expire inactive connections. */
        tv.tv_sec = 1;
        tv.tv_usec = 5000;

        /* Get the correct nfds value and set rfds */
        FD_ZERO(&rfds);
        FD_ZERO(&wfds);
#ifndef WIN32
        if (httpd->stop_pipe[0] >= 0) {
            FD_SET(httpd->stop_pipe[0], &rfds);
            nfds = httpd->stop_pipe[0] + 1;
        }
#endif
        if (httpd->open_connections < httpd->max_connections) {
            if (httpd->server_fd4 != -1) {
                FD_SET(httpd->server_fd4, &rfds);
                if (nfds <= httpd->server_fd4) {
                    nfds = httpd->server_fd4+1;
                }
            }
            if (httpd->server_fd6 != -1) {
                FD_SET(httpd->server_fd6, &rfds);
                if (nfds <= httpd->server_fd6) {
                    nfds = httpd->server_fd6+1;
                }
            }
        }
        if (httpd->callbacks.direct_poll) httpd->callbacks.direct_poll(NULL, NULL, 0);
        for (int i = 0; i < httpd->max_connections; i++) {
            int socket_fd;
            http_connection_t *connection = &httpd->connections[i];
            if (!connection->connected) {
                continue;
            }
            if (connection->pending_remove) {
                httpd_remove_connection(httpd, connection, 0);
                continue;
            }
            bool classic = connection->type == CONNECTION_TYPE_DIRECT_EVENT;
            if (classic && !connection->awaiting_reverse_reply && !connection->reverse_size && httpd->callbacks.direct_poll) {
                int len = httpd->callbacks.direct_poll(connection->user_data, connection->reverse_out, sizeof(connection->reverse_out));
                if (len < 0 || len >= (int)sizeof(connection->reverse_out)) {
                    httpd_remove_connection(httpd, connection, 0);
                    continue;
                }
                if (len > 0) {
                    connection->reverse_size = (size_t)len;
                    connection->reverse_sent = 0;
                    connection->last_active = now;
                }
            }
            if ((!classic || connection->awaiting_reverse_reply || connection->reverse_size) &&
                now - connection->last_active > timeout_limit) {
                logger_log(httpd->logger, LOGGER_WARNING,
                           "httpd closing dead connection on socket %d after timeout_limit = %d seconds of inactivity",
                            connection->socket_fd, timeout_limit);
                httpd_remove_connection(httpd, connection, 0);
                continue;
            }
            socket_fd = connection->socket_fd;
            if (connection->reverse_size) FD_SET(socket_fd, &wfds);
            FD_SET(socket_fd, &rfds);
            if (nfds <= socket_fd) {
                nfds = socket_fd + 1;
            }
        }

        nfds_set = select(nfds, &rfds, &wfds, NULL, &tv);
        if (nfds_set == 0) {
            /* Timeout happened */
            continue;
        } else if (nfds_set == -1) {
            int sock_err = SOCKET_GET_ERROR();
            logger_log(httpd->logger, LOGGER_ERR,
                       "httpd error in select: %d %s", sock_err, SOCKET_ERROR_STRING(sock_err));
            break;
        }

#ifndef WIN32
        if (httpd->stop_pipe[0] >= 0 && FD_ISSET(httpd->stop_pipe[0], &rfds)) break;
#endif
        if (httpd->open_connections < httpd->max_connections &&
            httpd->server_fd4 != -1 && FD_ISSET(httpd->server_fd4, &rfds)) {
            int ret = httpd_accept_connection(httpd, httpd->server_fd4, 0);
            if (ret == -1) {
                logger_log(httpd->logger, LOGGER_ERR, "httpd error in accept ipv4");
                break;
            } else if (ret == 0) {
                continue;
            }
        }
        if (httpd->open_connections < httpd->max_connections &&
            httpd->server_fd6 != -1 && FD_ISSET(httpd->server_fd6, &rfds)) {
            int ret = httpd_accept_connection(httpd, httpd->server_fd6, 1);
            if (ret == -1) {
                logger_log(httpd->logger, LOGGER_ERR, "httpd error in accept ipv6");
                break;
            } else if (ret == 0) {
                continue;
            }
        }
        for (int i = 0; i < httpd->max_connections; i++) {
            int recv_datalen = 0;
            http_connection_t *connection = &httpd->connections[i];

            if (!connection->connected) {
                continue;
            }
            if (connection->reverse_size && FD_ISSET(connection->socket_fd, &wfds)) {
                int flags = 0;
#ifdef MSG_NOSIGNAL
                flags |= MSG_NOSIGNAL;
#endif
#ifdef MSG_DONTWAIT
                flags |= MSG_DONTWAIT;
#endif
                int n = (int)send(connection->socket_fd, connection->reverse_out + connection->reverse_sent,
                                  connection->reverse_size - connection->reverse_sent, flags);
                if (n > 0) {
                    connection->reverse_sent += (size_t)n;
                    connection->last_active = time(NULL);
                    if (connection->reverse_sent == connection->reverse_size) {
                        connection->reverse_size = 0;
                        connection->awaiting_reverse_reply = true;
                    }
                } else {
                    int err = SOCKET_GET_ERROR();
                    if (n == 0 || (err != SOCKET_ERRORNAME(EINTR) && err != SOCKET_ERRORNAME(EAGAIN) &&
                                   err != SOCKET_ERRORNAME(EWOULDBLOCK))) {
                        httpd_remove_connection(httpd, connection, err);
                        continue;
                    }
                }
            }
            if (!FD_ISSET(connection->socket_fd, &rfds)) {
                continue;
            }
            /* If not in the middle of request, allocate one */
            if (!connection->request) {
                connection->request = http_request_init();
                assert(connection->request);
                logger_log(httpd->logger, LOGGER_DEBUG, "new request, connection %d, socket %d type %s",
                           i, connection->socket_fd, typename [connection->type]);
            }

            logger_log(httpd->logger, LOGGER_DEBUG, "httpd receiving on socket %d, connection %d",
                       connection->socket_fd, i);
            if (logger_debug) {
                logger_log(httpd->logger, LOGGER_DEBUG,"\nhttpd: current connections:");
                for (int i = 0; i < httpd->max_connections; i++) {
                    http_connection_t *connection = &httpd->connections[i];
                    if (!connection->connected || !connection->socket_fd) {
                        continue;
                    }
                    if (!FD_ISSET(connection->socket_fd, &rfds)) {
                        logger_log(httpd->logger, LOGGER_DEBUG, "connection %d type %d socket %d  conn %p %s", i,
                                   connection->type, connection->socket_fd,
                                   connection->user_data, typename [connection->type]);
                    } else {
                        logger_log(httpd->logger, LOGGER_DEBUG, "connection %d type %d socket %d  conn %p %s ACTIVE CONNECTION",
                                   i, connection->type, connection->socket_fd, connection->user_data, typename [connection->type]);
                    }
                }
                logger_log(httpd->logger, LOGGER_DEBUG, " ");
            }

            int ret = (int) recv(connection->socket_fd, buffer, sizeof(buffer), 0);
            if (ret == 0) {
                httpd_remove_connection(httpd, connection, 0);
                continue;
            } else if (ret == -1) {
                if (errno == SOCKET_ERRORNAME(EAGAIN) || errno == SOCKET_ERRORNAME(EWOULDBLOCK) || errno == SOCKET_ERRORNAME(EINTR)) {
                    continue;
                } else {
                    httpd_remove_connection(httpd, connection, SOCKET_GET_ERROR());
                    continue;
                }
            } else {
                connection->last_active = time(NULL);
                recv_datalen = ret;
            }
            if (connection->type == CONNECTION_TYPE_DIRECT_EVENT) {
                if (!connection->awaiting_reverse_reply ||
                    http_request_add_data(connection->request, buffer, recv_datalen) != 0) {
                    httpd_remove_connection(httpd, connection, 0);
                    continue;
                }
                if (http_request_is_complete(connection->request)) {
                    int body_len = 0;
                    const char *body = http_request_get_data(connection->request, &body_len);
                    int status = http_reverse_status(connection->request);
                    if (!httpd->callbacks.direct_reply || !httpd->callbacks.direct_reply(
                            connection->user_data, status, body, body_len)) {
                        httpd_remove_connection(httpd, connection, 0);
                        continue;
                    }
                    connection->awaiting_reverse_reply = false;
                    http_request_destroy(connection->request);
                    connection->request = http_reverse_response_init();
                    if (!connection->request) httpd_remove_connection(httpd, connection, 0);
                }
                continue;
            }
            if (connection->type == CONNECTION_TYPE_EVENT) {
            /* Parse PTTH HTTP response / EVENT message from data read from connection */
                ret = http_request_add_event_data(connection->request, buffer, (size_t) recv_datalen);
                if (ret != 0) {
                    logger_log(httpd->logger, LOGGER_ERR, "httd error in adding event data (too large?)): size = %d", recv_datalen);		  
                    httpd_remove_connection(httpd, connection, 0);
                    continue;
                }
                size_t header_len = 0;
                size_t body_len = 0;
                char *header = NULL;
                char *body = NULL;
                while (http_request_parse_event_data(connection->request, &header,  &header_len, &body, &body_len)) {
                    if (header) {
                        if (strlen(header) > 8 && !strncmp(header,"HTTP/1.1", 8)) {
                            logger_log(httpd->logger, LOGGER_DEBUG, "<<<<<< reverse-HTTP response:\n%s\n", header);
                        } else if (strlen(header) > 9 && !strncmp(header,"EVENT/1.0", 9)) {
                            if (body) {
                                logger_log(httpd->logger, LOGGER_INFO, "<<<<<< event message with Body:\n%s\n", header);
                            } else {
                                logger_log(httpd->logger, LOGGER_DEBUG, "<<<<<< event message without Body:\n%s\n", header);
                            }
                        } else {
                            char line[33] = {0};
                            strncpy(line, header, 32);
                            logger_log(httpd->logger, LOGGER_ERR, "<<<<<< unrecognized message on EVENT channel:\n%s\n", line);
                        }
                        free (header);
                    }
                    if (body) {
                        free (body);
                    }
                }
                continue;
            }
            /* Parse HTTP request from data read from connection */	    
            ret = http_request_add_data(connection->request, buffer, (size_t) recv_datalen);
            if (http_request_body_too_large(connection->request)) {
                const char *protocol = http_request_get_protocol(connection->request);
                const char *reply = protocol && !strncmp(protocol, "RTSP", 4)
                    ? "RTSP/1.0 413 Content Too Large\r\nConnection: close\r\nContent-Length: 0\r\n\r\n"
                    : "HTTP/1.1 413 Content Too Large\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
                send(connection->socket_fd, reply, strlen(reply), 0);
                httpd_remove_connection(httpd, connection, 0);
                continue;
            }
            if (http_request_has_error(connection->request)) {
                char *data = utils_data_to_text((const char *) buffer, recv_datalen);
                logger_log(httpd->logger, LOGGER_ERR, "httpd error in parsing: %s\n%s\n%s",
                           http_request_get_error_name(connection->request),
                           http_request_get_error_description(connection->request),
                           data);
                free (data);
                httpd_remove_connection(httpd, connection, 0);
                continue;
            }

            /* If request is finished, process and deallocate */
            if (http_request_is_complete(connection->request)) {
                http_response_t *response = NULL;
                // Callback the received data to raop
                if (logger_debug) {
                    const char *method = http_request_get_method(connection->request);
                    const char *url = http_request_get_url(connection->request);
                    const char *protocol = http_request_get_protocol(connection->request);
                    logger_log(httpd->logger, LOGGER_INFO, "httpd request received on socket %d, "
                               "connection %d, method = %s, url = %s, protocol = %s",
                               connection->socket_fd, i, method, url, protocol);
                }
                httpd->callbacks.conn_request(connection->user_data, connection->request, &response);
 
                if (response) {
                    int datalen = 0;
                    /* Get response data and datalen */
                    const char *data = http_response_get_data(response, &datalen);

                    bool is_upgrade_response = false;
                    if (datalen >= 12 && strncmp(data, "HTTP/1.1 101", 12) == 0){
                        is_upgrade_response = true;
                    }

                    int written = 0;
                    while (written < datalen) {
                        int ret = send(connection->socket_fd, data + written, datalen - written, 0);
                        if (ret == -1) {
                            logger_log(httpd->logger, LOGGER_ERR, "httpd error in sending data");
                            break;
                        }
                        written += ret;
                    }

                    if (is_upgrade_response && connection->type == CONNECTION_TYPE_DIRECT_EVENT) {
                        http_request_destroy(connection->request);
                        connection->request = http_reverse_response_init();
                        if (written != datalen || !connection->request)
                            http_response_set_disconnect(response, 1);
                    } else if (is_upgrade_response) {
                        if (http_request_upgrade_data(connection->request) == 0) {
                            http_request_set_reverse(connection->request);
                            connection->type = CONNECTION_TYPE_EVENT;
                            logger_log(httpd->logger, LOGGER_INFO, "socket %d upgraded to PTTH reverse-HTTP protocol", connection->socket_fd);
                        } else {
                            logger_log(httpd->logger, LOGGER_ERR, "failed to allocate memory for reverse-HTTP upgrade");
                            exit(1);
                        }
                    }

                    if (http_response_get_disconnect(response)) {
                        logger_log(httpd->logger, LOGGER_INFO, "Disconnecting on software request");
                        httpd_remove_connection(httpd, connection, 0);
                    }
                    http_response_destroy(response);
                } else {
                    logger_log(httpd->logger, LOGGER_WARNING, "httpd didn't get response");
                }

		// destroy the request unless the connection is CONNECTION_TYPE_EVENT, in which case it persists until the connection ends
                if (connection->type != CONNECTION_TYPE_EVENT && connection->type != CONNECTION_TYPE_DIRECT_EVENT) {
                    http_request_destroy(connection->request);
                    connection->request = NULL;
                }

            } else {
                logger_log(httpd->logger, LOGGER_DEBUG, "Request not complete, waiting for more data...");
            }
        }
    }

    /* Remove all connections that are still connected */
    for (int i = 0; i < httpd->max_connections; i++) {
        http_connection_t *connection = &httpd->connections[i];

        if (!connection->connected) {
            continue;
        }
        logger_log(httpd->logger, LOGGER_INFO, "Removing connection for socket %d", connection->socket_fd);
        httpd_remove_connection(httpd, connection, 0);
    }

    /* Close server sockets since they are not used any more */
    if (httpd->server_fd4 != -1) {
        shutdown(httpd->server_fd4, SHUT_RDWR);
        CLOSESOCKET(httpd->server_fd4);
        httpd->server_fd4 = -1;
    }
    if (httpd->server_fd6 != -1) {
        shutdown(httpd->server_fd6, SHUT_RDWR);
        CLOSESOCKET(httpd->server_fd6);
        httpd->server_fd6 = -1;
    }

    // Ensure running reflects the actual state
    MUTEX_LOCK(httpd->run_mutex);
    httpd->running = 0;
#ifndef WIN32
    close_stop_pipe(httpd);
#endif
    MUTEX_UNLOCK(httpd->run_mutex);

    logger_log(httpd->logger, LOGGER_DEBUG, "Exiting httpd thread");

    return 0;
}

/* HarmonyOS: probe whether outbound sockets work at all, for diagnostics. */
static void httpd_probe_outbound(logger_t *logger)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1) {
        logger_log(logger, LOGGER_ERR, "socket(AF_INET) failed, errno=%d", errno);
        return;
    }
    struct sockaddr_in peer;
    memset(&peer, 0, sizeof(peer));
    peer.sin_family = AF_INET;
    peer.sin_port = htons(53);
    inet_pton(AF_INET, "223.5.5.5", &peer.sin_addr);
    int rc = connect(fd, (struct sockaddr *) &peer, sizeof(peer));
    struct sockaddr_in local;
    socklen_t llen = sizeof(local);
    if (getsockname(fd, (struct sockaddr *) &local, &llen) == 0) {
        char buf[32];
        inet_ntop(AF_INET, &local.sin_addr, buf, sizeof(buf));
        logger_log(logger, LOGGER_INFO, "outbound socket ok (connect=%d, local=%s)", rc, buf);
    } else {
        logger_log(logger, LOGGER_WARNING, "outbound socket getsockname failed, errno=%d", errno);
    }
    CLOSESOCKET(fd);
}

int
httpd_get_server_fd4(httpd_t *httpd) {
    if (!httpd) return -2;
    return httpd->server_fd4;
}

int
httpd_start(httpd_t *httpd, unsigned short *port)
{
    /* How many connection attempts are kept in queue */
    int backlog = 5;
    /* HarmonyOS / restricted sandboxes: fall back to alternative ports when the
       requested one cannot be bound. 0 is excluded: an ephemeral port would make
       the value advertised in DNS-SD unstable. */
    static const unsigned short fallbacks[] = { 5000, 5001, 5002, 8008, 8009, 9000, 21000 };

    assert(httpd);
    assert(port);

    MUTEX_LOCK(httpd->run_mutex);
    if (httpd->running || !httpd->joined) {
        MUTEX_UNLOCK(httpd->run_mutex);
        return 0;
    }

    unsigned short requested = *port;
    unsigned short candidate = requested;
    unsigned short last_err = 0;
    for (int attempt = 0; ; attempt++) {
        *port = candidate;
        last_err = 0;
        httpd->server_fd4 = netutils_init_socket(port, 0, 0);
        if (httpd->server_fd4 == -1) {
            last_err = (unsigned short) SOCKET_GET_ERROR();
            logger_log(httpd->logger, LOGGER_ERR,
                       "bind/init IPv4 socket on port %d failed, errno=%d",
                       (int) candidate, (int) last_err);
            if (last_err == EADDRINUSE && attempt == 0) {
                /* genuinely occupied: never steal another app's port implicitly */
                logger_log(httpd->logger, LOGGER_ERR, "port %d is in use by another process", (int) candidate);
            }
        } else if (httpd->server_fd4 < -1) {
            /* netutils returns negative errno values on some builds */
            last_err = (unsigned short) (-httpd->server_fd4);
            logger_log(httpd->logger, LOGGER_ERR,
                       "bind/init IPv4 socket on port %d failed, errno=%d",
                       (int) candidate, (int) last_err);
            httpd->server_fd4 = -1;
        } else {
            break;
        }
        if (attempt >= (int) (sizeof(fallbacks) / sizeof(fallbacks[0]))) {
            logger_log(httpd->logger, LOGGER_ERR,
                       "no usable TCP port (last errno=%d)", (int) last_err);
            if (attempt == 0 && last_err == 0) {
                httpd_probe_outbound(httpd->logger);
            }
            MUTEX_UNLOCK(httpd->run_mutex);
            return -1;
        }
        candidate = fallbacks[attempt];
        logger_log(httpd->logger, LOGGER_WARNING, "retrying with TCP port %d", (int) candidate);
    }
    if (*port != requested) {
        logger_log(httpd->logger, LOGGER_WARNING,
                   "requested TCP port %d unavailable, listening on %d instead",
                   (int) requested, (int) (*port));
    }
    httpd->server_fd6 = netutils_init_socket(port, 1, 0);
        if (httpd->server_fd6 < -1) {
            httpd->server_fd6 = -1;
        }
        if (httpd->server_fd6 == -1) {
            logger_log(httpd->logger, LOGGER_WARNING, "Error initialising IPv6 socket %d", SOCKET_GET_ERROR());
            logger_log(httpd->logger, LOGGER_WARNING, "Continuing without IPv6 support");
        }

    if (httpd->server_fd4 != -1 && listen(httpd->server_fd4, backlog) == -1) {
        logger_log(httpd->logger, LOGGER_ERR, "Error listening to IPv4 socket");
        CLOSESOCKET(httpd->server_fd4);
        CLOSESOCKET(httpd->server_fd6);
        MUTEX_UNLOCK(httpd->run_mutex);
        return -2;
    }
    if (httpd->server_fd6 != -1 && listen(httpd->server_fd6, backlog) == -1) {
        logger_log(httpd->logger, LOGGER_ERR, "Error listening to IPv6 socket");
        CLOSESOCKET(httpd->server_fd4);
        CLOSESOCKET(httpd->server_fd6);
        MUTEX_UNLOCK(httpd->run_mutex);
        return -2;
    }
    logger_log(httpd->logger, LOGGER_INFO, "Initialized server socket(s)");

#ifndef WIN32
    /* An application may synchronously release the receiver on its UI thread.
       Wake select immediately without polling more frequently while idle. */
    if (pipe(httpd->stop_pipe) == 0) {
        if (httpd->stop_pipe[0] >= FD_SETSIZE ||
            fcntl(httpd->stop_pipe[0], F_SETFD, FD_CLOEXEC) == -1 ||
            fcntl(httpd->stop_pipe[1], F_SETFD, FD_CLOEXEC) == -1) {
            close_stop_pipe(httpd);
        }
    } else {
        httpd->stop_pipe[0] = httpd->stop_pipe[1] = -1;
    }
#endif
    /* Set values correctly and create new thread */
    httpd->running = 1;
    httpd->joined = 0;
    THREAD_CREATE(httpd->thread, httpd_thread, httpd);
    if (!httpd->thread) {
        httpd->running = 0;
        httpd->joined = 1;
#ifndef WIN32
        close_stop_pipe(httpd);
#endif
        CLOSESOCKET(httpd->server_fd4);
        if (httpd->server_fd6 != -1) CLOSESOCKET(httpd->server_fd6);
        httpd->server_fd4 = httpd->server_fd6 = -1;
        MUTEX_UNLOCK(httpd->run_mutex);
        return -2;
    }
    MUTEX_UNLOCK(httpd->run_mutex);

    return 1;
}

int
httpd_is_running(httpd_t *httpd)
{
    int running;

    assert(httpd);

    MUTEX_LOCK(httpd->run_mutex);
    running = httpd->running || !httpd->joined;
    MUTEX_UNLOCK(httpd->run_mutex);

    return running;
}

void
httpd_stop(httpd_t *httpd)
{
    assert(httpd);

    MUTEX_LOCK(httpd->run_mutex);
    if (!httpd->running || httpd->joined) {
        MUTEX_UNLOCK(httpd->run_mutex);
        return;
    }
    httpd->running = 0;
#ifndef WIN32
    if (httpd->stop_pipe[1] >= 0) {
        /* Only the first stop writes, and the worker keeps the read end open
           until it acquires this mutex at exit. */
        ssize_t result;
        do { result = write(httpd->stop_pipe[1], "s", 1); } while (result < 0 && errno == EINTR);
    }
#endif
    MUTEX_UNLOCK(httpd->run_mutex);

    THREAD_JOIN(httpd->thread);

    MUTEX_LOCK(httpd->run_mutex);
    httpd->joined = 1;
    MUTEX_UNLOCK(httpd->run_mutex);
}
