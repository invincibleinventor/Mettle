/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "util/disk_cache.h"
#include "util/os_file.h"
#include "util/ralloc.h"
#include "util/string_buffer.h"

#include "msl.h"

#ifndef METTLE_MSL_INCLUDE
#define METTLE_MSL_INCLUDE "/usr/share/mettle/msl/include"
#endif

#define MAX_PARAMS 64

extern char **environ;

enum param_kind {
   PARAM_BUFFER,
   PARAM_THREADGROUP,
   PARAM_SYSTEM,
};

struct param {
   enum param_kind kind;
   unsigned index;
   bool implicit;
   const char *system;
   const char *name;
   bool read_only;
};

struct kernel {
   const char *name;
   const char *host_name;
   bool is_template;
   struct param params[MAX_PARAMS];
   unsigned num_params;
};

struct entry {
   const char *host_name;
   const char *function;
   const struct kernel *kernel;
};

struct compiler {
   void *ctx;
   const char *dir;
   char *error;

   const char *text;
   size_t len;

   struct kernel *kernels;
   unsigned num_kernels;
   struct entry *entries;
   unsigned num_entries;
};

static const char *const system_values[] = {
   "thread_position_in_grid",
   "threads_per_grid",
   "threadgroup_position_in_grid",
   "threadgroups_per_grid",
   "thread_position_in_threadgroup",
   "threads_per_threadgroup",
   "thread_index_in_threadgroup",
   "thread_index_in_simdgroup",
   "simdgroup_index_in_threadgroup",
   "threads_per_simdgroup",
   "simdgroups_per_threadgroup",
   "thread_execution_width",
   "thread_index_in_quadgroup",
   "quadgroup_index_in_threadgroup",
   "quadgroups_per_threadgroup",
   "dispatch_threads_per_threadgroup",
   "dispatch_simdgroups_per_threadgroup",
   "dispatch_quadgroups_per_threadgroup",
   "grid_origin",
   "grid_size",
};

static bool
failf(struct compiler *c, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   char *msg = ralloc_vasprintf(c->ctx, fmt, ap);
   va_end(ap);
   if (!c->error)
      c->error = msg;
   return false;
}

static bool
is_ident(char ch)
{
   return isalnum((unsigned char)ch) || ch == '_';
}

static size_t
skip_string(const char *s, size_t len, size_t i)
{
   char quote = s[i++];
   while (i < len && s[i] != quote) {
      if (s[i] == '\\')
         i++;
      i++;
   }
   return i < len ? i + 1 : len;
}

static size_t
skip_blank(const char *s, size_t len, size_t i)
{
   for (;;) {
      while (i < len && isspace((unsigned char)s[i]))
         i++;
      if (i + 1 < len && s[i] == '/' && s[i + 1] == '/') {
         while (i < len && s[i] != '\n')
            i++;
      } else if (i + 1 < len && s[i] == '/' && s[i + 1] == '*') {
         i += 2;
         while (i + 1 < len && !(s[i] == '*' && s[i + 1] == '/'))
            i++;
         i = i + 2 < len ? i + 2 : len;
      } else if (i < len && s[i] == '#' && (i == 0 || s[i - 1] == '\n')) {
         while (i < len && s[i] != '\n')
            i++;
      } else {
         return i;
      }
   }
}

static size_t
match_close(const char *s, size_t len, size_t i, char open, char close)
{
   int depth = 0;
   for (; i < len; i++) {
      if (s[i] == '"' || s[i] == '\'') {
         i = skip_string(s, len, i) - 1;
      } else if (s[i] == open) {
         depth++;
      } else if (s[i] == close && --depth == 0) {
         return i;
      }
   }
   return len;
}

static size_t
match_angle(const char *s, size_t len, size_t i)
{
   int depth = 0;
   for (; i < len; i++) {
      if (s[i] == '(') {
         i = match_close(s, len, i, '(', ')');
      } else if (s[i] == '<') {
         depth++;
      } else if (s[i] == '>' && --depth == 0) {
         return i;
      } else if (s[i] == ';' || s[i] == '{') {
         return len;
      }
   }
   return len;
}

static bool
attribute_at(const char *s, size_t len, size_t i)
{
   if (i + 1 >= len || s[i] != '[' || s[i + 1] != '[')
      return false;
   size_t j = skip_blank(s, len, i + 2);
   return j < len && (isalpha((unsigned char)s[j]) || s[j] == '_');
}

static size_t
attribute_end(const char *s, size_t len, size_t i)
{
   size_t j = i + 2;
   while (j + 1 < len) {
      if (s[j] == '"' || s[j] == '\'') {
         j = skip_string(s, len, j);
      } else if (s[j] == '(') {
         j = match_close(s, len, j, '(', ')') + 1;
      } else if (s[j] == ']' && s[j + 1] == ']') {
         return j + 2;
      } else {
         j++;
      }
   }
   return len;
}

static bool
word_at(const char *s, size_t len, size_t i, const char *word)
{
   size_t n = strlen(word);
   return i + n <= len && !memcmp(s + i, word, n) && (i + n == len || !is_ident(s[i + n])) &&
          (i == 0 || !is_ident(s[i - 1]));
}

static char *
trim(void *ctx, const char *s, size_t n)
{
   while (n && isspace((unsigned char)*s)) {
      s++;
      n--;
   }
   while (n && isspace((unsigned char)s[n - 1]))
      n--;
   return ralloc_strndup(ctx, s, n);
}

static const char *
attribute_value(void *ctx, const char *attr, size_t n, const char *name, bool *found)
{
   size_t len = strlen(name);
   for (size_t i = 0; i + len <= n; i++) {
      if (!word_at(attr, n, i, name))
         continue;
      *found = true;
      size_t j = skip_blank(attr, n, i + len);
      if (j >= n || attr[j] != '(')
         return NULL;
      size_t e = match_close(attr, n, j, '(', ')');
      return trim(ctx, attr + j + 1, e - j - 1);
   }
   *found = false;
   return NULL;
}

static bool
parse_param(struct compiler *c, struct kernel *k, const char *p, size_t n)
{
   if (k->num_params == MAX_PARAMS)
      return failf(c, "%s has more than %u parameters", k->name, MAX_PARAMS);

   size_t a = 0;
   while (a < n && !attribute_at(p, n, a))
      a++;

   struct param *param = &k->params[k->num_params++];
   memset(param, 0, sizeof(*param));

   if (a == n) {
      size_t ne = n;
      while (ne && !is_ident(p[ne - 1]))
         ne--;
      size_t nb = ne;
      while (nb && is_ident(p[nb - 1]))
         nb--;
      param->name = ralloc_strndup(c->ctx, p + nb, ne - nb);
      if (!memchr(p, '*', n) && !memchr(p, '&', n))
         return failf(c, "parameter %s of %s has no attribute", param->name, k->name);
      param->kind = PARAM_BUFFER;
      param->implicit = true;
      for (size_t i = 0; i < nb; i++) {
         if (word_at(p, nb, i, "const"))
            param->read_only = true;
      }
      return true;
   }

   size_t e = attribute_end(p, n, a);
   const char *attr = p + a + 2;
   size_t attr_len = e - a - 4;

   size_t ne = a;
   while (ne && !is_ident(p[ne - 1]))
      ne--;
   size_t nb = ne;
   while (nb && is_ident(p[nb - 1]))
      nb--;
   param->name = ralloc_strndup(c->ctx, p + nb, ne - nb);

   bool found;
   const char *v = attribute_value(c->ctx, attr, attr_len, "buffer", &found);
   if (found) {
      param->kind = PARAM_BUFFER;
      param->index = v ? strtoul(v, NULL, 0) : 0;
      size_t star = 0;
      while (star < a && p[star] != '*' && p[star] != '&')
         star++;
      for (size_t i = 0; i < star; i++) {
         if (word_at(p, star, i, "const") || word_at(p, star, i, "constant"))
            param->read_only = true;
      }
      return true;
   }

   v = attribute_value(c->ctx, attr, attr_len, "threadgroup", &found);
   if (found) {
      param->kind = PARAM_THREADGROUP;
      param->index = v ? strtoul(v, NULL, 0) : 0;
      return true;
   }

   for (unsigned i = 0; i < sizeof(system_values) / sizeof(system_values[0]); i++) {
      attribute_value(c->ctx, attr, attr_len, system_values[i], &found);
      if (found) {
         param->kind = PARAM_SYSTEM;
         param->system = system_values[i];
         return true;
      }
   }

   return failf(c, "parameter %s of %s has an attribute Mettle does not support yet: [[%s]]",
                param->name, k->name, trim(c->ctx, attr, attr_len));
}

static bool
parse_kernel(struct compiler *c, size_t at, size_t after, const char *host_name)
{
   const char *s = c->text;
   size_t len = c->len;

   size_t back = at;
   while (back && isspace((unsigned char)s[back - 1]))
      back--;
   bool is_template = back && s[back - 1] == '>';

   size_t i = skip_blank(s, len, after);
   while (attribute_at(s, len, i)) {
      size_t e = attribute_end(s, len, i);
      bool found;
      const char *h = attribute_value(c->ctx, s + i + 2, e - i - 4, "host_name", &found);
      if (found && h && h[0] == '"')
         host_name = ralloc_strndup(c->ctx, h + 1, strlen(h) - 2);
      i = skip_blank(s, len, e);
   }
   if (!word_at(s, len, i, "void"))
      return failf(c, "a kernel that does not return void");
   i = skip_blank(s, len, i + 4);

   size_t name_start = i;
   while (i < len && is_ident(s[i]))
      i++;
   if (i == name_start)
      return failf(c, "a kernel without a name");

   c->kernels = reralloc(c->ctx, c->kernels, struct kernel, c->num_kernels + 1);
   struct kernel *k = &c->kernels[c->num_kernels++];
   memset(k, 0, sizeof(*k));
   k->name = ralloc_strndup(c->ctx, s + name_start, i - name_start);
   k->host_name = host_name;
   k->is_template = is_template;

   i = skip_blank(s, len, i);
   if (i >= len || s[i] != '(')
      return failf(c, "kernel %s has no parameter list", k->name);
   size_t close = match_close(s, len, i, '(', ')');

   size_t start = i + 1;
   int depth = 0;
   for (size_t j = start; j <= close; j++) {
      char ch = s[j];
      if (ch == '"' || ch == '\'') {
         j = skip_string(s, len, j) - 1;
      } else if (ch == '(' || ch == '[' || ch == '{' || ch == '<') {
         depth++;
      } else if (ch == ')' || ch == ']' || ch == '}' || ch == '>') {
         depth--;
      }
      if ((ch == ',' && depth == 0) || j == close) {
         size_t b = skip_blank(s, len, start);
         if (b < j && !parse_param(c, k, s + start, j - start))
            return false;
         start = j + 1;
      }
   }

   uint64_t used = 0;
   for (unsigned j = 0; j < k->num_params; j++) {
      if (k->params[j].kind == PARAM_BUFFER && !k->params[j].implicit)
         used |= 1ull << k->params[j].index;
   }
   unsigned next = 0;
   for (unsigned j = 0; j < k->num_params; j++) {
      if (!k->params[j].implicit)
         continue;
      while (used & (1ull << next))
         next++;
      k->params[j].index = next++;
   }
   return true;
}

static bool
add_entry(struct compiler *c, const char *host_name, const char *function)
{
   const char *lt = strchr(function, '<');
   size_t end = lt ? (size_t)(lt - function) : strlen(function);
   while (end && isspace((unsigned char)function[end - 1]))
      end--;
   size_t begin = end;
   while (begin && is_ident(function[begin - 1]))
      begin--;

   const struct kernel *k = NULL;
   for (unsigned i = 0; i < c->num_kernels; i++) {
      if (strlen(c->kernels[i].name) == end - begin &&
          !memcmp(c->kernels[i].name, function + begin, end - begin))
         k = &c->kernels[i];
   }
   if (!k)
      return failf(c, "%s instantiates %s, which is not a kernel", host_name, function);

   c->entries = reralloc(c->ctx, c->entries, struct entry, c->num_entries + 1);
   c->entries[c->num_entries++] = (struct entry){host_name, function, k};
   return true;
}

static bool
scan(struct compiler *c)
{
   const char *s = c->text;
   size_t len = c->len;

   for (size_t i = 0; i < len;) {
      if (s[i] == '"' || s[i] == '\'') {
         i = skip_string(s, len, i);
         continue;
      }
      if (s[i] == '/' || (s[i] == '#' && (i == 0 || s[i - 1] == '\n'))) {
         size_t j = skip_blank(s, len, i);
         if (j != i) {
            i = j;
            continue;
         }
      }
      if (attribute_at(s, len, i)) {
         size_t e = attribute_end(s, len, i);
         const char *attr = s + i + 2;
         size_t n = e - i - 4;
         bool is_kernel, has_host;
         attribute_value(c->ctx, attr, n, "kernel", &is_kernel);
         const char *host = attribute_value(c->ctx, attr, n, "host_name", &has_host);

         if (has_host) {
            size_t j = skip_blank(s, len, e);
            while (attribute_at(s, len, j)) {
               size_t f = attribute_end(s, len, j);
               attribute_value(c->ctx, s + j + 2, f - j - 4, "kernel", &is_kernel);
               j = skip_blank(s, len, f);
            }
            if (word_at(s, len, j, "decltype")) {
               size_t open = skip_blank(s, len, j + 8);
               size_t close = match_close(s, len, open, '(', ')');
               if (!host || host[0] != '"')
                  return failf(c, "a host_name that is not a string literal");
               if (!add_entry(c, ralloc_strndup(c->ctx, host + 1, strlen(host) - 2),
                              trim(c->ctx, s + open + 1, close - open - 1)))
                  return false;
               i = close;
               continue;
            }
            if (is_kernel) {
               if (!host || host[0] != '"')
                  return failf(c, "a host_name that is not a string literal");
               if (!parse_kernel(c, i, e, ralloc_strndup(c->ctx, host + 1, strlen(host) - 2)))
                  return false;
               i = e;
               continue;
            }
         }
         if (is_kernel && !parse_kernel(c, i, e, NULL))
            return false;
         i = e;
         continue;
      }
      if (word_at(s, len, i, "kernel")) {
         size_t j = skip_blank(s, len, i + 6);
         if (word_at(s, len, j, "void") && !parse_kernel(c, i, i + 6, NULL))
            return false;
      }
      i++;
   }

   for (unsigned i = 0; i < c->num_kernels; i++) {
      const struct kernel *k = &c->kernels[i];
      if (k->is_template)
         continue;
      c->entries = reralloc(c->ctx, c->entries, struct entry, c->num_entries + 1);
      c->entries[c->num_entries++] =
         (struct entry){k->host_name ? k->host_name : k->name, k->name, k};
   }

   if (!c->num_entries)
      return failf(c, "the source has no kernels");
   return true;
}

static bool
vector_type_name(const char *s, size_t n)
{
   static const char *const bases[] = {
      "bool", "char", "uchar", "short", "ushort", "int", "uint",
      "long", "ulong", "half", "float", "bfloat",
   };
   if (n < 2 || s[n - 1] < '2' || s[n - 1] > '4')
      return false;
   for (unsigned i = 0; i < sizeof(bases) / sizeof(bases[0]); i++) {
      if (strlen(bases[i]) == n - 1 && !memcmp(bases[i], s, n - 1))
         return true;
   }
   return false;
}

static char *
rewrite(struct compiler *c)
{
   const char *s = c->text;
   size_t len = c->len;
   struct _mesa_string_buffer *out = _mesa_string_buffer_create(c->ctx, len + 4096);
   size_t copied = 0;
   const char *prev_word = NULL;
   size_t prev_len = 0;

#define FLUSH(upto)                                                           \
   do {                                                                       \
      _mesa_string_buffer_append_len(out, s + copied, (upto) - copied);       \
      copied = (upto);                                                        \
   } while (0)

   for (size_t i = 0; i < len;) {
      if (s[i] == '"' || s[i] == '\'') {
         i = skip_string(s, len, i);
         continue;
      }
      if (s[i] == '/' || (s[i] == '#' && (i == 0 || s[i - 1] == '\n'))) {
         size_t j = skip_blank(s, len, i);
         if (j != i) {
            i = j;
            continue;
         }
      }
      if (attribute_at(s, len, i)) {
         FLUSH(i);
         i = copied = attribute_end(s, len, i);
         _mesa_string_buffer_append_char(out, ' ');
         continue;
      }
      if (is_ident(s[i]) && (i == 0 || !is_ident(s[i - 1]))) {
         size_t b = i;
         while (i < len && is_ident(s[i]))
            i++;
         size_t n = i - b;
         bool after_operator = prev_word && prev_len == 8 && !memcmp(prev_word, "operator", 8);
         size_t j = skip_blank(s, len, i);

         if (n == 6 && !memcmp(s + b, "kernel", 6) && word_at(s, len, j, "void")) {
            FLUSH(b);
            copied = i;
         } else if (n == 11 && !memcmp(s + b, "static_cast", 11) && j < len && s[j] == '<') {
            FLUSH(b);
            _mesa_string_buffer_append(out, "::metal::__mettle_static_cast");
            copied = i;
         } else if (!after_operator && vector_type_name(s + b, n) && j < len && s[j] == '(') {
            FLUSH(b);
            _mesa_string_buffer_printf(out, "__mettle_vec<%.*s>", (int)n, s + b);
            copied = i;
         } else if (!after_operator && n == 3 && !memcmp(s + b, "vec", 3) && j < len && s[j] == '<') {
            size_t close = match_angle(s, len, j);
            size_t k = close < len ? skip_blank(s, len, close + 1) : len;
            if (k < len && s[k] == '(') {
               FLUSH(b);
               _mesa_string_buffer_printf(out, "__mettle_vec<::metal::vec%.*s>",
                                          (int)(close + 1 - j), s + j);
               copied = close + 1;
               i = close + 1;
            }
         }
         prev_word = s + b;
         prev_len = n;
         continue;
      }
      if (!isspace((unsigned char)s[i])) {
         prev_word = NULL;
         prev_len = 0;
      }
      i++;
   }
   FLUSH(len);
#undef FLUSH

   for (unsigned i = 0; i < c->num_entries; i++)
      _mesa_string_buffer_printf(out, "\nextern \"C\" __constant auto __mettle_entry_%u = &%s;\n",
                                 i, c->entries[i].function);
   return out->buf;
}

static char *
path(struct compiler *c, const char *name)
{
   return ralloc_asprintf(c->ctx, "%s/%s", c->dir, name);
}

static bool
write_file(struct compiler *c, const char *file, const char *data, size_t size)
{
   FILE *f = fopen(file, "wb");
   if (!f)
      return failf(c, "cannot write %s: %s", file, strerror(errno));
   bool ok = fwrite(data, 1, size, f) == size;
   ok &= fclose(f) == 0;
   return ok ? true : failf(c, "cannot write %s", file);
}

static char *
read_file(struct compiler *c, const char *file, size_t *size)
{
   FILE *f = fopen(file, "rb");
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   long n = ftell(f);
   fseek(f, 0, SEEK_SET);
   char *data = ralloc_size(c->ctx, n + 1);
   size_t got = fread(data, 1, n, f);
   fclose(f);
   data[got] = 0;
   if (size)
      *size = got;
   return data;
}

static const char *
clang_name(void)
{
   const char *clang = getenv("METTLE_CLANG");
   return clang && *clang ? clang : "clang";
}

static bool
run_clang(struct compiler *c, const char *const *args, unsigned num_args)
{
   const char **argv = ralloc_array(c->ctx, const char *, num_args + 2);
   argv[0] = clang_name();
   memcpy(argv + 1, args, num_args * sizeof(*args));
   argv[num_args + 1] = NULL;

   const char *log = path(c, "clang.log");
   posix_spawn_file_actions_t actions;
   posix_spawn_file_actions_init(&actions);
   posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
   posix_spawn_file_actions_addopen(&actions, 2, log, O_WRONLY | O_CREAT | O_TRUNC, 0600);

   pid_t pid;
   int err = posix_spawnp(&pid, argv[0], &actions, NULL, (char *const *)argv, environ);
   posix_spawn_file_actions_destroy(&actions);
   if (err)
      return failf(c, "cannot run %s: %s", argv[0], strerror(err));

   int status;
   while (waitpid(pid, &status, 0) < 0) {
      if (errno != EINTR)
         return failf(c, "cannot wait for %s: %s", argv[0], strerror(errno));
   }
   if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
      return true;

   char *text = read_file(c, log, NULL);
   return failf(c, "%s", text && *text ? text : "clang failed");
}

static const char *
param_type(void *ctx, const char *define, unsigned index, unsigned *addrspace)
{
   const char *open = strchr(define, '(');
   if (!open)
      return NULL;
   const char *p = open + 1;
   for (unsigned i = 0; i < index; i++) {
      int depth = 0;
      while (*p && (depth || (*p != ',' && *p != ')'))) {
         if (*p == '(' || *p == '<' || *p == '[' || *p == '{')
            depth++;
         else if (*p == ')' || *p == '>' || *p == ']' || *p == '}')
            depth--;
         else if (*p == '"')
            p = strchr(p + 1, '"');
         if (!p)
            return NULL;
         p++;
      }
      if (*p != ',')
         return NULL;
      p++;
   }
   while (*p == ' ')
      p++;
   *addrspace = 0;
   if (!strncmp(p, "ptr", 3)) {
      if (!strncmp(p, "ptr addrspace(", 14))
         *addrspace = strtoul(p + 14, NULL, 10);
      return "ptr";
   }
   if (*p == '<') {
      const char *e = strchr(p, '>');
      return e ? ralloc_strndup(ctx, p, e + 1 - p) : NULL;
   }
   size_t n = strcspn(p, " ,)");
   return ralloc_strndup(ctx, p, n);
}

static const char *
system_type_name(const char *ir)
{
   static const struct {
      const char *ir, *name;
   } names[] = {
      {"i32", "uint"},          {"<2 x i32>", "uint2"},     {"<3 x i32>", "uint3"},
      {"i16", "ushort"},        {"<2 x i16>", "ushort2"},   {"<3 x i16>", "ushort3"},
   };
   for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
      if (!strcmp(names[i].ir, ir))
         return names[i].name;
   }
   return NULL;
}

static char *
entry_module(struct compiler *c, const char *ll, const struct entry *e, unsigned index)
{
   char *key = ralloc_asprintf(c->ctx, "@__mettle_entry_%u = ", index);
   const char *g = strstr(ll, key);
   const char *at = g ? strstr(g, "constant ptr @") : NULL;
   if (!at) {
      failf(c, "%s: clang did not emit the kernel", e->host_name);
      return NULL;
   }
   at += strlen("constant ptr ");
   size_t n = 1;
   while (is_ident(at[n]) || at[n] == '.' || at[n] == '$')
      n++;
   char *symbol = ralloc_strndup(c->ctx, at, n);
   char *renamed = ralloc_asprintf(c->ctx, "@\"%s\"", e->host_name);

   struct _mesa_string_buffer *out = _mesa_string_buffer_create(c->ctx, strlen(ll) + 4096);
   struct _mesa_string_buffer *r = _mesa_string_buffer_create(c->ctx, 1024);
   char *define = NULL;
   unsigned max_md = 0;

   for (const char *line = ll; *line;) {
      const char *end = strchr(line, '\n');
      size_t len = end ? (size_t)(end - line) : strlen(line);
      char *l = ralloc_strndup(c->ctx, line, len);
      line += len + (end ? 1 : 0);

      if (!strncmp(l, "@__mettle_entry_", 16) || (l[0] == '$' && strstr(l, " = comdat ")))
         continue;
      if (l[0] == '!' && isdigit((unsigned char)l[1])) {
         unsigned id = strtoul(l + 1, NULL, 10);
         if (id + 1 > max_md)
            max_md = id + 1;
      }

      _mesa_string_buffer_clear(r);
      for (const char *p = l; *p;) {
         if (!strncmp(p, symbol, n) && !is_ident(p[n]) && p[n] != '.' && p[n] != '$') {
            _mesa_string_buffer_append(r, renamed);
            p += n;
         } else if (!strncmp(p, " comdat", 7) && !is_ident(p[7])) {
            p += 7;
            if (*p == '(') {
               const char *close = strchr(p, ')');
               p = close ? close + 1 : p + strlen(p);
            }
         } else if (!strncmp(p, ", comdat", 8) && !is_ident(p[8])) {
            p += 8;
            if (*p == '(') {
               const char *close = strchr(p, ')');
               p = close ? close + 1 : p + strlen(p);
            }
         } else {
            _mesa_string_buffer_append_char(r, *p);
            p++;
         }
      }
      if (!strncmp(r->buf, "define ", 7) && strstr(r->buf, renamed))
         define = ralloc_strndup(c->ctx, r->buf, r->length);
      _mesa_string_buffer_append_len(out, r->buf, r->length);
      _mesa_string_buffer_append_char(out, '\n');
   }

   if (!define) {
      failf(c, "%s: clang did not emit a body for the kernel", e->host_name);
      return NULL;
   }

   unsigned kernel_md = max_md, args_md = max_md + 1, empty_md = max_md + 2;
   unsigned version_md = max_md + 3, language_md = max_md + 4, first_arg = max_md + 5;
   const struct kernel *k = e->kernel;

   _mesa_string_buffer_printf(out, "!air.kernel = !{!%u}\n", kernel_md);
   _mesa_string_buffer_printf(out, "!air.version = !{!%u}\n", version_md);
   _mesa_string_buffer_printf(out, "!air.language_version = !{!%u}\n", language_md);
   _mesa_string_buffer_printf(out, "!%u = !{ptr %s, !%u, !%u}\n", kernel_md, renamed, empty_md, args_md);
   _mesa_string_buffer_printf(out, "!%u = !{}\n", empty_md);
   _mesa_string_buffer_printf(out, "!%u = !{i32 2, i32 7, i32 0}\n", version_md);
   _mesa_string_buffer_printf(out, "!%u = !{!\"Metal\", i32 3, i32 2, i32 0}\n", language_md);

   _mesa_string_buffer_printf(out, "!%u = !{", args_md);
   for (unsigned i = 0; i < k->num_params; i++)
      _mesa_string_buffer_printf(out, "%s!%u", i ? ", " : "", first_arg + i);
   _mesa_string_buffer_append(out, "}\n");

   for (unsigned i = 0; i < k->num_params; i++) {
      const struct param *p = &k->params[i];
      unsigned as = 0;
      const char *type = param_type(c->ctx, define, i, &as);
      if (!type) {
         failf(c, "%s: kernel parameter %u (%s) is missing after compilation", e->host_name, i,
               p->name);
         return NULL;
      }

      switch (p->kind) {
      case PARAM_BUFFER:
      case PARAM_THREADGROUP:
         if (strcmp(type, "ptr")) {
            failf(c, "%s: parameter %s is a buffer but compiled to %s", e->host_name, p->name,
                  type);
            return NULL;
         }
         _mesa_string_buffer_printf(out,
                                   "!%u = !{i32 %u, !\"air.buffer\", !\"air.location_index\", i32 %u, "
                                   "i32 1, !\"%s\", !\"air.address_space\", i32 %u, "
                                   "!\"air.arg_name\", !\"%s\"}\n",
                                   first_arg + i, i, p->index,
                                   p->read_only || as == 2 ? "air.read" : "air.read_write",
                                   p->kind == PARAM_THREADGROUP ? 3 : as, p->name);
         break;
      case PARAM_SYSTEM: {
         const char *tn = system_type_name(type);
         if (!tn) {
            failf(c, "%s: system value %s has type %s", e->host_name, p->system, type);
            return NULL;
         }
         _mesa_string_buffer_printf(out,
                                   "!%u = !{i32 %u, !\"air.%s\", !\"air.arg_type_name\", !\"%s\", "
                                   "!\"air.arg_name\", !\"%s\"}\n",
                                   first_arg + i, i, p->system, tn, p->name);
         break;
      }
      }
   }
   return out->buf;
}

static void
remove_dir(const char *dir)
{
   static const char *const names[] = {"source.metal", "preprocessed.ii", "rewritten.clcpp",
                                       "compiled.ll", "clang.log"};
   char file[4096];
   for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
      snprintf(file, sizeof(file), "%s/%s", dir, names[i]);
      unlink(file);
   }
   for (unsigned i = 0;; i++) {
      snprintf(file, sizeof(file), "%s/entry%u.ll", dir, i);
      bool ll = unlink(file) == 0;
      snprintf(file, sizeof(file), "%s/entry%u.bc", dir, i);
      bool bc = unlink(file) == 0;
      if (!ll && !bc)
         break;
   }
   rmdir(dir);
}

static const char *
include_dir(void *mem_ctx)
{
   const char *env = getenv("METTLE_MSL_INCLUDE");
   if (env && *env)
      return env;

   Dl_info info;
   if (dladdr((void *)include_dir, &info) && info.dli_fname) {
      const char *slash = strrchr(info.dli_fname, '/');
      if (slash) {
         char *dir = ralloc_asprintf(mem_ctx, "%.*s/../share/mettle/msl/include",
                                     (int)(slash - info.dli_fname), info.dli_fname);
         struct stat st;
         if (!stat(dir, &st) && S_ISDIR(st.st_mode))
            return dir;
      }
   }
   return METTLE_MSL_INCLUDE;
}

static int
compare_names(const void *a, const void *b)
{
   return strcmp(*(char *const *)a, *(char *const *)b);
}

static void
hash_tree(void *ctx, struct mesa_blake3 *h, const char *dir, const char *rel)
{
   DIR *d = opendir(dir);
   if (!d)
      return;

   char **names = NULL;
   unsigned count = 0;
   struct dirent *e;
   while ((e = readdir(d))) {
      if (e->d_name[0] == '.')
         continue;
      names = reralloc(ctx, names, char *, count + 1);
      names[count++] = ralloc_strdup(ctx, e->d_name);
   }
   closedir(d);
   if (count)
      qsort(names, count, sizeof(*names), compare_names);

   for (unsigned i = 0; i < count; i++) {
      char *full = ralloc_asprintf(ctx, "%s/%s", dir, names[i]);
      char *name = ralloc_asprintf(ctx, "%s/%s", rel, names[i]);
      struct stat st;
      if (stat(full, &st))
         continue;
      _mesa_blake3_update(h, name, strlen(name) + 1);
      if (S_ISDIR(st.st_mode)) {
         hash_tree(ctx, h, full, name);
         continue;
      }
      size_t size = 0;
      char *data = os_read_file(full, &size);
      _mesa_blake3_update(h, &size, sizeof(size));
      if (data)
         _mesa_blake3_update(h, data, size);
      free(data);
   }
}

static void
hash_clang(void *ctx, struct mesa_blake3 *h)
{
   const char *clang = clang_name();
   _mesa_blake3_update(h, clang, strlen(clang) + 1);

   const char *found = strchr(clang, '/') ? clang : NULL;
   const char *path = getenv("PATH");
   for (const char *p = path; !found && p && *p;) {
      size_t len = strcspn(p, ":");
      char *candidate = ralloc_asprintf(ctx, "%.*s/%s", (int)len, p, clang);
      if (len && !access(candidate, X_OK))
         found = candidate;
      p += len + (p[len] == ':');
   }

   struct stat st;
   if (found && !stat(found, &st)) {
      _mesa_blake3_update(h, &st.st_ino, sizeof(st.st_ino));
      _mesa_blake3_update(h, &st.st_size, sizeof(st.st_size));
      _mesa_blake3_update(h, &st.st_mtim, sizeof(st.st_mtim));
   }
}

void
msl_compiler_id(blake3_hash id)
{
   void *ctx = ralloc_context(NULL);
   struct mesa_blake3 h;
   _mesa_blake3_init(&h);
   disk_cache_get_function_identifier((void *)msl_compile, &h);
   hash_tree(ctx, &h, include_dir(ctx), "");
   hash_clang(ctx, &h);
   _mesa_blake3_final(&h, id);
   ralloc_free(ctx);
}

bool
msl_compile(void *mem_ctx, const char *source, bool fast_math,
            struct msl_function **functions, unsigned *count, const char **error)
{
   struct compiler c = {.ctx = ralloc_context(mem_ctx)};

   const char *tmp = getenv("TMPDIR");
   char *dir = ralloc_asprintf(c.ctx, "%s/mettle-msl-XXXXXX", tmp && *tmp ? tmp : "/tmp");
   if (!mkdtemp(dir)) {
      *error = ralloc_asprintf(mem_ctx, "cannot make a directory for the compiler: %s",
                               strerror(errno));
      ralloc_free(c.ctx);
      return false;
   }
   c.dir = dir;

   const char *include = include_dir(c.ctx);

   const char *src = path(&c, "source.metal");
   const char *pre = path(&c, "preprocessed.ii");
   const char *rew = path(&c, "rewritten.clcpp");
   const char *ll = path(&c, "compiled.ll");
   bool ok = write_file(&c, src, source, strlen(source));

   if (ok) {
      const char *args[] = {
         "-cc1", "-E", "-triple", "spirv64-unknown-unknown", "-cl-std=clc++2021",
         "-cl-ext=+cl_khr_fp16", "-x", "clcpp", "-I", include, "-include", "metal_stdlib",
         "-o", pre, src,
      };
      ok = run_clang(&c, args, sizeof(args) / sizeof(args[0]));
   }

   if (ok) {
      size_t size;
      c.text = read_file(&c, pre, &size);
      c.len = size;
      ok = c.text && scan(&c);
   }

   if (ok) {
      char *rewritten = rewrite(&c);
      ok = write_file(&c, rew, rewritten, strlen(rewritten));
   }

   if (ok) {
      const char *args[] = {
         "-cc1", "-triple", "spirv64-unknown-unknown", "-cl-std=clc++2021",
         "-cl-ext=+cl_khr_fp16", "-cl-single-precision-constant", "-O2", "-w", "-ffp-contract=fast",
         "-emit-llvm", "-x", "clcpp", "-o", ll, rew, "-cl-fast-relaxed-math",
      };
      unsigned n = sizeof(args) / sizeof(args[0]);
      ok = run_clang(&c, args, fast_math ? n : n - 1);
   }

   const char *ir = ok ? read_file(&c, ll, NULL) : NULL;
   ok &= ir != NULL;

   struct msl_function *out = ok ? ralloc_array(mem_ctx, struct msl_function, c.num_entries) : NULL;
   for (unsigned i = 0; ok && i < c.num_entries; i++) {
      char *module = entry_module(&c, ir, &c.entries[i], i);
      if (!module) {
         ok = false;
         break;
      }
      char *mod_ll = ralloc_asprintf(c.ctx, "%s/entry%u.ll", dir, i);
      char *mod_bc = ralloc_asprintf(c.ctx, "%s/entry%u.bc", dir, i);
      ok = write_file(&c, mod_ll, module, strlen(module));
      if (ok) {
         const char *args[] = {
            "-cc1", "-triple", "spirv64-unknown-unknown", "-x", "ir", "-O0",
            "-disable-llvm-passes", "-emit-llvm-bc", "-o", mod_bc, mod_ll,
         };
         ok = run_clang(&c, args, sizeof(args) / sizeof(args[0]));
      }
      size_t size = 0;
      char *bc = ok ? read_file(&c, mod_bc, &size) : NULL;
      if (ok && !bc)
         ok = failf(&c, "%s: clang did not write bitcode", c.entries[i].host_name);
      if (ok) {
         out[i] = (struct msl_function){
            ralloc_strdup(mem_ctx, c.entries[i].host_name),
            ralloc_memdup(mem_ctx, bc, size),
            size,
         };
      }
   }

   if (!getenv("METTLE_MSL_KEEP"))
      remove_dir(dir);
   else
      fprintf(stderr, "Mettle: compiler files kept in %s\n", dir);

   if (!ok) {
      *error = ralloc_strdup(mem_ctx, c.error ? c.error : "the Metal compiler failed");
      ralloc_free(c.ctx);
      return false;
   }

   *functions = out;
   *count = c.num_entries;
   ralloc_free(c.ctx);
   return true;
}
