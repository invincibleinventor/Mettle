/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mettle.h"

int
main(int argc, char **argv)
{
   if (argc < 2) {
      fprintf(stderr, "usage: %s source.metal [--fast]\n", argv[0]);
      return 2;
   }

   FILE *f = fopen(argv[1], "rb");
   if (!f) {
      perror(argv[1]);
      return 2;
   }
   fseek(f, 0, SEEK_END);
   long size = ftell(f);
   fseek(f, 0, SEEK_SET);
   char *source = calloc(1, size + 1);
   if (fread(source, 1, size, f) != (size_t)size) {
      perror(argv[1]);
      return 2;
   }
   fclose(f);

   struct mettle_device *dev = mettle_device_create();
   if (!dev) {
      fprintf(stderr, "%s\n", mettle_error(NULL));
      return 1;
   }

   bool fast = argc > 2 && !strcmp(argv[2], "--fast");
   struct mettle_library *lib = mettle_library_create_from_source(dev, source, fast);
   if (!lib) {
      fprintf(stderr, "%s\n", mettle_error(dev));
      return 1;
   }

   unsigned failed = 0, count = mettle_library_function_count(lib);
   for (unsigned i = 0; i < count; i++) {
      const char *name = mettle_library_function_name(lib, i);
      struct mettle_pipeline *p = mettle_pipeline_create(lib, name);
      if (p) {
         printf("ok   %s\n", name);
         mettle_pipeline_destroy(p);
      } else {
         printf("FAIL %s: %s\n", name, mettle_error(dev));
         failed++;
      }
   }

   mettle_library_destroy(lib);
   mettle_device_destroy(dev);
   free(source);
   return failed != 0;
}
