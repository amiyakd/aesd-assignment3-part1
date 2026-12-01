#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <syslog.h>

#define PORT 9000
#define BACKLOG 10
#define BUFFER_SIZE 1024
#define DATA_FILE "/var/tmp/aesdsocketdata"

static volatile sig_atomic_t exit_requested = 0;

/* Signal handler */
static void signal_handler(int signal_number)
{
    (void)signal_number;
    exit_requested = 1;
}

/* Send all bytes, handling partial sends */
static int send_all(int fd, const char *buffer, size_t length)
{
    size_t total_sent = 0;

    while (total_sent < length) {
        ssize_t sent = send(fd, buffer + total_sent,
                            length - total_sent, MSG_NOSIGNAL);

        if (sent < 0) {
            if (errno == EINTR)
                continue;

            return -1;
        }

        if (sent == 0)
            return -1;

        total_sent += (size_t)sent;
    }

    return 0;
}

/* Send complete contents of the data file to client */
static int send_file(int client_fd)
{
    char buffer[BUFFER_SIZE];
    int fd;
    ssize_t bytes_read;

    fd = open(DATA_FILE, O_RDONLY);

    if (fd == -1) {
        syslog(LOG_ERR, "Failed to open data file: %s",
               strerror(errno));
        return -1;
    }

    while ((bytes_read = read(fd, buffer, sizeof(buffer))) > 0) {
        if (send_all(client_fd, buffer, (size_t)bytes_read) == -1) {
            syslog(LOG_ERR, "Failed to send data: %s",
                   strerror(errno));
            close(fd);
            return -1;
        }
    }

    if (bytes_read < 0) {
        syslog(LOG_ERR, "Failed to read data file: %s",
               strerror(errno));
        close(fd);
        return -1;
    }

    close(fd);
    return 0;
}

/* Receive client data and append complete newline packets */
static int receive_data(int client_fd)
{
    char buffer[BUFFER_SIZE];
    char *packet = NULL;
    size_t packet_length = 0;
    ssize_t bytes_received;
    int result = 0;

    while (!exit_requested) {
        bytes_received = recv(client_fd, buffer, sizeof(buffer), 0);

        if (bytes_received < 0) {
            if (errno == EINTR && exit_requested)
                break;

            if (errno == EINTR)
                continue;

            syslog(LOG_ERR, "recv failed: %s", strerror(errno));
            result = -1;
            break;
        }

        if (bytes_received == 0) {
            break;
        }

        for (ssize_t i = 0; i < bytes_received; i++) {
            char *new_packet;

            new_packet = realloc(packet, packet_length + 1);

            if (new_packet == NULL) {
                syslog(LOG_ERR, "Memory allocation failed");
                free(packet);
                return -1;
            }

            packet = new_packet;
            packet[packet_length++] = buffer[i];

            /* A newline completes one packet */
            if (buffer[i] == '\n') {
                int fd = open(DATA_FILE,
                              O_WRONLY | O_CREAT | O_APPEND,
                              0644);

                if (fd == -1) {
                    syslog(LOG_ERR, "Failed to open data file: %s",
                           strerror(errno));
                    free(packet);
                    return -1;
                }

                size_t written = 0;

                while (written < packet_length) {
                    ssize_t count = write(fd, packet + written,
                                          packet_length - written);

                    if (count < 0) {
                        if (errno == EINTR)
                            continue;

                        syslog(LOG_ERR, "File write failed: %s",
                               strerror(errno));
                        close(fd);
                        free(packet);
                        return -1;
                    }

                    if (count == 0) {
                        close(fd);
                        free(packet);
                        return -1;
                    }

                    written += (size_t)count;
                }

                close(fd);

                free(packet);
                packet = NULL;
                packet_length = 0;

                /* Send accumulated file contents */
                if (send_file(client_fd) == -1) {
                    result = -1;
                    goto cleanup;
                }
            }
        }
    }

cleanup:
    free(packet);
    return result;
}

int main(int argc, char *argv[])
{
    int daemon_mode = 0;

    if (argc == 2 && strcmp(argv[1], "-d") == 0) {
        daemon_mode = 1;
    } else if (argc != 1) {
        fprintf(stderr, "Usage: %s [-d]\n", argv[0]);
        return EXIT_FAILURE;
    }

    int server_fd;
    int client_fd;
    struct sockaddr_in server_addr;
    struct sockaddr_in client_addr;
    socklen_t client_len;

    struct sigaction sa;

    openlog("aesdsocket", LOG_PID, LOG_USER);

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGINT, &sa, NULL) == -1 ||
        sigaction(SIGTERM, &sa, NULL) == -1) {
        syslog(LOG_ERR, "sigaction failed: %s", strerror(errno));
        closelog();
        return -1;
    }

    server_fd = socket(AF_INET, SOCK_STREAM, 0);

    if (server_fd == -1) {
        syslog(LOG_ERR, "socket failed: %s", strerror(errno));
        closelog();
        return -1;
    }

    int reuse = 1;

    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR,
                   &reuse, sizeof(reuse)) == -1) {
        syslog(LOG_ERR, "setsockopt failed: %s", strerror(errno));
        close(server_fd);
        closelog();
        return -1;
    }

    memset(&server_addr, 0, sizeof(server_addr));

    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(PORT);

    if (bind(server_fd, (struct sockaddr *)&server_addr,
             sizeof(server_addr)) == -1) {
        syslog(LOG_ERR, "bind failed: %s", strerror(errno));
        close(server_fd);
        closelog();
        return -1;
    }

    if (listen(server_fd, BACKLOG) == -1) {
        syslog(LOG_ERR, "listen failed: %s", strerror(errno));
        close(server_fd);
        closelog();
        return -1;
    }
    if (daemon_mode) {
        if (daemon(0, 0) == -1) {
            syslog(LOG_ERR, "daemon failed: %s", strerror(errno));
            close(server_fd);
            closelog();
            return -1;
        }
    }

    while (!exit_requested) {
        client_len = sizeof(client_addr);

        client_fd = accept(server_fd,
                           (struct sockaddr *)&client_addr,
                           &client_len);

        if (client_fd == -1) {
            if (errno == EINTR && exit_requested)
                break;

            if (errno == EINTR)
                continue;

            syslog(LOG_ERR, "accept failed: %s", strerror(errno));
            continue;
        }

        char client_ip[INET_ADDRSTRLEN];

        if (inet_ntop(AF_INET, &client_addr.sin_addr,
                      client_ip, sizeof(client_ip)) == NULL) {
            snprintf(client_ip, sizeof(client_ip), "unknown");
        }
        syslog(LOG_INFO, "Accepted connection from %s", client_ip);

        receive_data(client_fd);

        close(client_fd);

	syslog(LOG_INFO, "Closed connection from %s", client_ip);
    }

    syslog(LOG_INFO, "Caught signal, exiting");

    close(server_fd);
    unlink(DATA_FILE);

    closelog();

    return 0;
}
