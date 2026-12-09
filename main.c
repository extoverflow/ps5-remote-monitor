/* SPDX-License-Identifier: GPL-3.0-or-later */
/* remote-monitor: serve the PS5's CPU and SoC temperatures as JSON over HTTP.

   Start it with the PS5 Web File Manager ("Launch ELF") or Payload Manager.

     GET http://<ps5>:18999/temps   (or /)
       -> {"cpu":40,"soc":38,"cpu_mhz":800,"time":1764373200,"interval":30}
     POST /stop                    stops the payload (same as the stop file)

   One copy at a time (lock file /data/remote-monitor/temps.lock).
   Stop it by creating /data/remote-monitor/temps.stop (it deletes that file and exits).

   The temperatures are read every INTERVAL seconds and cached in memory; a request
   never samples or blocks the sampler. Temperature calls as in the SDK's samples/hwinfo. */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DIR      "/data/remote-monitor"
#define STOP     DIR "/temps.stop"
#define LOCK     DIR "/temps.lock"
#define OLD_JSON DIR "/temps.json"   /* written by older builds; removed on start */
#define INTERVAL 30
#define PORT     18999
#define REQ_MAX  1024

typedef struct notify_request {
  char useless1[45];
  char message[3075];
} notify_request_t;

int sceKernelSendNotificationRequest(int, notify_request_t*, size_t, int);
int sceKernelGetCpuTemperature(int *);
int sceKernelGetSocSensorTemperature(int, int *);
long sceKernelGetCpuFrequency(void);
int sceNetInit(void);


static void
notify(const char *msg) {
  notify_request_t req;

  memset(&req, 0, sizeof req);
  strncpy(req.message, msg, sizeof req.message - 1);
  sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}


static int
send_all(int fd, const char *buf, size_t len) {
  while(len > 0) {
    ssize_t n = send(fd, buf, len, 0);

    if(n <= 0) {
      return -1;
    }
    buf += n;
    len -= (size_t)n;
  }
  return 0;
}


static void
send_json(int fd, const char *status, const char *body) {
  char hdr[256];
  int len = snprintf(hdr, sizeof hdr,
                     "HTTP/1.1 %s\r\n"
                     "Content-Type: application/json\r\n"
                     "Cache-Control: no-store\r\n"
                     "Connection: close\r\n"
                     "Content-Length: %zu\r\n\r\n",
                     status, strlen(body));

  if(len > 0) {
    send_all(fd, hdr, (size_t)len);
  }
  send_all(fd, body, strlen(body));
}


/* Answer one request, then the caller closes the socket. HTTP/1.0-style:
   read the request line, reply, close. Never blocks for more than 2 s. */
static int
serve_conn(int fd, const char *json) {
  char req[REQ_MAX];
  char *path, *end, *query;
  struct pollfd p = { .fd = fd, .events = POLLIN, .revents = 0 };
  ssize_t n;
  int stop = 0;

  if(poll(&p, 1, 2000) <= 0) {
    return 0;
  }
  n = recv(fd, req, sizeof req - 1, 0);
  if(n <= 0) {
    return 0;
  }
  req[n] = '\0';

  if(strncmp(req, "GET ", 4) == 0) {
    path = req + 4;
  } else if(strncmp(req, "POST ", 5) == 0) {
    path = req + 5;
  } else {
    send_json(fd, "400 Bad Request", "{\"error\":\"bad request\"}\n");
    return 0;
  }
  end = strchr(path, ' ');
  if(end) {
    *end = '\0';
  }
  query = strchr(path, '?');
  if(query) {
    *query = '\0';
  }

  if(strncmp(req, "POST ", 5) == 0 && !strcmp(path, "/stop")) {
    send_json(fd, "200 OK", "{\"stopping\":true}\n");
    stop = 1;
  } else if(!strcmp(path, "/temps") || !strcmp(path, "/")) {
    send_json(fd, "200 OK", json);
  } else {
    send_json(fd, "404 Not Found", "{\"error\":\"not found\"}\n");
  }
  return stop;
}


int
main() {
  char msg[128];
  char json[256], cpu_s[16], soc_s[16];
  struct sockaddr_in addr;
  struct pollfd p;
  socklen_t alen;
  int one = 1;
  int cpu = 0, soc = 0;
  int cpu_ok, soc_ok;
  int srv, lock;

  mkdir(DIR, 0777);
  lock = open(LOCK, O_CREAT | O_RDWR, 0666);
  if(lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) {
    notify("remote-monitor: already running");
    return 0;
  }
  unlink(STOP);
  unlink(OLD_JSON);
  signal(SIGPIPE, SIG_IGN);

  /* Sockets work on a booted console already; ignore an EEXIST from a second init. */
  sceNetInit();

  srv = socket(AF_INET, SOCK_STREAM, 0);
  if(srv < 0) {
    snprintf(msg, sizeof msg, "remote-monitor: socket() failed: %s", strerror(errno));
    notify(msg);
    return 1;
  }
  setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

  memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(PORT);
  alen = sizeof addr;
  if(bind(srv, (struct sockaddr *)&addr, alen) || listen(srv, 8)) {
    snprintf(msg, sizeof msg, "remote-monitor: bind :%d failed: %s", PORT, strerror(errno));
    notify(msg);
    return 1;
  }

  for(int first = 1; ; first = 0) {
    cpu_ok = sceKernelGetCpuTemperature(&cpu) == 0;
    soc_ok = sceKernelGetSocSensorTemperature(0, &soc) == 0;
    if(cpu_ok) snprintf(cpu_s, sizeof cpu_s, "%d", cpu); else strcpy(cpu_s, "null");
    if(soc_ok) snprintf(soc_s, sizeof soc_s, "%d", soc); else strcpy(soc_s, "null");
    snprintf(json, sizeof json,
             "{\"cpu\":%s,\"soc\":%s,\"cpu_mhz\":%ld,\"time\":%ld,\"interval\":%d}\n",
             cpu_s, soc_s, sceKernelGetCpuFrequency() / (1000*1000),
             (long)time(NULL), INTERVAL);

    if(first) {
      snprintf(msg, sizeof msg, "remote-monitor on :%d: CPU %s C, SoC %s C",
               PORT, cpu_ok ? cpu_s : "-", soc_ok ? soc_s : "-");
      notify(msg);
    }

    for(int i = 0; i < INTERVAL; i++) {
      if(access(STOP, F_OK) == 0) {
        unlink(STOP);
        notify("remote-monitor stopped");
        close(lock);
        return 0;
      }
      p.fd = srv;
      p.events = POLLIN;
      p.revents = 0;
      if(poll(&p, 1, 1000) > 0) {
        int c = accept(srv, NULL, NULL);

        if(c >= 0) {
          int stopped = serve_conn(c, json);

          close(c);
          if(stopped) {
            notify("remote-monitor stopped");
            close(lock);
            return 0;
          }
        }
      }
    }
  }
}
