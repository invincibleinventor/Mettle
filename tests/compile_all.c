/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include "mettle.h"

#define TIMEOUT_SECONDS 60
#define MIN2(a, b) ((a) < (b) ? (a) : (b))

enum status { PENDING, OK, FAILED, CRASHED };

struct result {
   enum status status;
   char *name;
   char *message;
};

static void *
read_file(const char *path, size_t *size)
{
   FILE *f = fopen(path, "rb");
   if (!f)
      return NULL;

   fseek(f, 0, SEEK_END);
   long len = ftell(f);
   fseek(f, 0, SEEK_SET);

   void *data = len > 0 ? malloc(len) : NULL;
   if (data && fread(data, 1, len, f) != (size_t)len) {
      free(data);
      data = NULL;
   }

   fclose(f);
   *size = data ? (size_t)len : 0;
   return data;
}

static void
one_line(char *s)
{
   for (; *s; s++) {
      if (*s == '\n' || *s == '\t')
         *s = ' ';
   }
}

static void
run_child(int out, const void *data, size_t size, unsigned first)
{
   FILE *f = fdopen(out, "w");
   setvbuf(f, NULL, _IOLBF, 0);

   struct mettle_device *dev = mettle_device_create();
   if (!dev) {
      fprintf(f, "E %s\n", mettle_error(NULL));
      _exit(1);
   }

   struct mettle_library *lib = mettle_library_create(dev, data, size);
   if (!lib) {
      fprintf(f, "E %s\n", mettle_error(dev));
      _exit(1);
   }

   unsigned count = mettle_library_function_count(lib);
   fprintf(f, "N %u\n", count);

   for (unsigned i = first; i < count; i++) {
      const char *name = mettle_library_function_name(lib, i);
      fprintf(f, "B %u %s\n", i, name);

      struct mettle_constant constants[256];
      unsigned num_constants =
         mettle_library_function_constants(lib, i, constants, 256);

      alarm(TIMEOUT_SECONDS);
      struct mettle_pipeline *p = mettle_pipeline_create_specialized(
         lib, name, constants, MIN2(num_constants, 256));
      alarm(0);

      if (p) {
         fprintf(f, "R %u ok\n", i);
         mettle_pipeline_destroy(p);
      } else {
         char *msg = strdup(mettle_error(dev));
         one_line(msg);
         fprintf(f, "R %u fail %s\n", i, msg);
         free(msg);
      }
   }

   mettle_library_destroy(lib);
   mettle_device_destroy(dev);
   fclose(f);
   _exit(0);
}

static const char *
strip_name(const char *msg, const char *name)
{
   size_t len = strlen(name);
   if (!strncmp(msg, name, len) && !strncmp(msg + len, ": ", 2))
      return msg + len + 2;
   return msg;
}

static int
compare_count(const void *a, const void *b)
{
   const unsigned *x = a, *y = b;
   return (int)y[1] - (int)x[1];
}

int
main(int argc, char **argv)
{
   if (argc < 2 || argc > 3) {
      fprintf(stderr, "usage: %s LIB.metallib [results.tsv]\n", argv[0]);
      return 2;
   }

   size_t size;
   void *data = read_file(argv[1], &size);
   if (!data) {
      fprintf(stderr, "cannot read %s\n", argv[1]);
      return 1;
   }

   struct result *results = NULL;
   unsigned count = 0, next = 0;

   setrlimit(RLIMIT_CORE, &(struct rlimit){0, 0});

   for (;;) {
      int fds[2];
      if (pipe(fds))
         return 1;

      pid_t pid = fork();
      if (pid == 0) {
         close(fds[0]);
         run_child(fds[1], data, size, next);
      }
      close(fds[1]);

      FILE *in = fdopen(fds[0], "r");
      char *line = NULL;
      size_t cap = 0;
      int current = -1;

      while (getline(&line, &cap, in) > 0) {
         line[strcspn(line, "\n")] = 0;

         if (line[0] == 'E') {
            fprintf(stderr, "%s\n", line + 2);
            return 1;
         } else if (line[0] == 'N' && !results) {
            count = strtoul(line + 2, NULL, 10);
            results = calloc(count, sizeof(*results));
         } else if (line[0] == 'B') {
            char *end;
            current = strtoul(line + 2, &end, 10);
            results[current].name = strdup(end + 1);
         } else if (line[0] == 'R') {
            char *end;
            unsigned i = strtoul(line + 2, &end, 10);
            bool ok = !strncmp(end + 1, "ok", 2);
            results[i].status = ok ? OK : FAILED;
            if (!ok)
               results[i].message =
                  strdup(strip_name(end + 6, results[i].name));
            current = -1;
            next = i + 1;
         }
      }

      free(line);
      fclose(in);

      int wstatus;
      waitpid(pid, &wstatus, 0);

      if (current < 0)
         break;

      char msg[64];
      int sig = WIFSIGNALED(wstatus) ? WTERMSIG(wstatus) : 0;
      snprintf(msg, sizeof(msg), "crash: %s",
               sig == SIGALRM ? "timeout" : sig ? strsignal(sig) : "exit");
      results[current].status = CRASHED;
      results[current].message = strdup(msg);
      next = current + 1;

      fprintf(stderr, "%s: %s\n", results[current].name, msg);
      if (next >= count)
         break;
   }

   unsigned ok = 0, failed = 0, crashed = 0;
   char **kinds = calloc(count + 1, sizeof(*kinds));
   unsigned (*tally)[2] = calloc(count + 1, sizeof(*tally));
   unsigned num_kinds = 0;

   for (unsigned i = 0; i < count; i++) {
      struct result *r = &results[i];
      ok += r->status == OK;
      failed += r->status == FAILED;
      crashed += r->status == CRASHED;

      if (r->status != FAILED && r->status != CRASHED)
         continue;

      unsigned k = 0;
      while (k < num_kinds && strcmp(kinds[k], r->message))
         k++;
      if (k == num_kinds) {
         kinds[num_kinds] = r->message;
         tally[num_kinds][0] = num_kinds;
         num_kinds++;
      }
      tally[k][1]++;
   }

   qsort(tally, num_kinds, sizeof(*tally), compare_count);

   printf("%u kernels: %u ok, %u failed, %u crashed (%.1f%%)\n", count, ok,
          failed, crashed, count ? 100.0 * ok / count : 0.0);
   for (unsigned k = 0; k < num_kinds && k < 40; k++)
      printf("%7u  %s\n", tally[k][1], kinds[tally[k][0]]);

   if (argc == 3) {
      FILE *f = fopen(argv[2], "w");
      static const char *names[] = {"pending", "ok", "failed", "crashed"};
      for (unsigned i = 0; f && i < count; i++)
         fprintf(f, "%s\t%s\t%s\n", results[i].name ? results[i].name : "",
                 names[results[i].status],
                 results[i].message ? results[i].message : "");
      if (f)
         fclose(f);
   }

   return 0;
}
