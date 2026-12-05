/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "objects.h"

#include <objc/hooks.h>

static _Thread_local id *pool_objects;
static _Thread_local NSUInteger pool_count, pool_capacity;

void
mettle_objc_autorelease(id object)
{
   if (pool_count == pool_capacity) {
      pool_capacity = pool_capacity ? pool_capacity * 2 : 256;
      pool_objects = realloc(pool_objects, pool_capacity * sizeof(id));
   }
   pool_objects[pool_count++] = object;
}

static id
unrecognized(id self, SEL sel, ...)
{
   fprintf(stderr, "Mettle: %c[%s %s] is not implemented\n",
           class_isMetaClass(object_getClass(self)) ? '+' : '-',
           object_getClassName(self), sel_getName(sel));
   abort();
}

static IMP
forward(id self, SEL sel)
{
   (void)self;
   (void)sel;
   return unrecognized;
}

__attribute__((constructor)) static void
install_forwarding(void)
{
   __objc_msg_forward2 = forward;
}

@implementation NSObject

+ (void)initialize
{
}

+ (id)alloc
{
   return class_createInstance(self, 0);
}

+ (id)allocWithZone:(void *)zone
{
   (void)zone;
   return [self alloc];
}

+ (id)new
{
   return [[self alloc] init];
}

+ (Class)class
{
   return self;
}

+ (BOOL)respondsToSelector:(SEL)sel
{
   return class_respondsToSelector(object_getClass(self), sel);
}

- (id)init
{
   return self;
}

- (id)retain
{
   atomic_fetch_add_explicit(&extra_refs, 1, memory_order_relaxed);
   return self;
}

- (void)release
{
   if (atomic_fetch_sub_explicit(&extra_refs, 1, memory_order_acq_rel) == 0)
      [self dealloc];
}

- (id)autorelease
{
   mettle_objc_autorelease(self);
   return self;
}

- (NSUInteger)retainCount
{
   return (NSUInteger)atomic_load(&extra_refs) + 1;
}

- (void)dealloc
{
   object_dispose(self);
}

- (Class)class
{
   return object_getClass(self);
}

- (BOOL)respondsToSelector:(SEL)sel
{
   return class_respondsToSelector(object_getClass(self), sel);
}

- (BOOL)isKindOfClass:(Class)cls
{
   for (Class c = object_getClass(self); c; c = class_getSuperclass(c)) {
      if (c == cls)
         return YES;
   }
   return NO;
}

- (NSUInteger)hash
{
   return (NSUInteger)self;
}

- (BOOL)isEqual:(id)other
{
   return self == other;
}

- (id)self
{
   return self;
}

@end

@implementation NSAutoreleasePool

- (id)init
{
   mark = pool_count;
   return self;
}

- (void)drain
{
   while (pool_count > mark)
      [pool_objects[--pool_count] release];
   [super release];
}

- (void)release
{
   [self drain];
}

@end

@implementation NSString

+ (id)string
{
   return [[[self alloc] initWithBytes:"" length:0] autorelease];
}

+ (id)stringWithString:(NSString *)other
{
   return [[[self alloc] initWithBytes:[other UTF8String]
                                length:[other length]] autorelease];
}

+ (id)stringWithUTF8String:(const char *)s
{
   return s ? [[[self alloc] initWithBytes:s length:strlen(s)] autorelease] : nil;
}

+ (id)stringWithCString:(const char *)s encoding:(NSUInteger)encoding
{
   (void)encoding;
   return [self stringWithUTF8String:s];
}

- (id)initWithBytes:(const char *)s length:(NSUInteger)n
{
   chars = malloc(n + 1);
   memcpy(chars, s, n);
   chars[n] = 0;
   len = n;
   return self;
}

- (void)dealloc
{
   free(chars);
   [super dealloc];
}

- (const char *)UTF8String
{
   return chars;
}

- (const char *)cStringUsingEncoding:(NSUInteger)encoding
{
   (void)encoding;
   return chars;
}

- (const char *)fileSystemRepresentation
{
   return chars;
}

- (NSUInteger)length
{
   return len;
}

- (BOOL)isEqualToString:(NSString *)other
{
   return other && len == [other length] && !memcmp(chars, [other UTF8String], len);
}

- (BOOL)isEqual:(id)other
{
   return [other isKindOfClass:[NSString class]] && [self isEqualToString:other];
}

- (NSUInteger)hash
{
   NSUInteger h = 5381;
   for (NSUInteger i = 0; i < len; i++)
      h = h * 33 + (unsigned char)chars[i];
   return h;
}

@end

NSError *
mettle_objc_error(const char *fmt, ...)
{
   char text[1024];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(text, sizeof(text), fmt, ap);
   va_end(ap);
   return [NSError errorWithMessage:text];
}

@implementation NSError

+ (id)errorWithMessage:(const char *)text
{
   NSError *e = [[self alloc] init];
   e->message = [[NSString stringWithUTF8String:text] retain];
   e->code = 1;
   return [e autorelease];
}

- (void)dealloc
{
   [message release];
   [super dealloc];
}

- (NSString *)localizedDescription
{
   return message;
}

- (NSInteger)code
{
   return code;
}

@end

@implementation NSArray

+ (id)array
{
   return [[[self alloc] initWithObjects:NULL count:0] autorelease];
}

+ (id)arrayWithObject:(id)object
{
   return [[[self alloc] initWithObjects:&object count:1] autorelease];
}

+ (id)arrayWithObjects:(const id *)objects count:(NSUInteger)n
{
   return [[[self alloc] initWithObjects:objects count:n] autorelease];
}

- (id)initWithObjects:(const id *)objects count:(NSUInteger)n
{
   items = n ? malloc(n * sizeof(id)) : NULL;
   for (NSUInteger i = 0; i < n; i++)
      items[i] = [objects[i] retain];
   count = n;
   return self;
}

- (void)dealloc
{
   for (NSUInteger i = 0; i < count; i++)
      [items[i] release];
   free(items);
   [super dealloc];
}

- (NSUInteger)count
{
   return count;
}

- (id)objectAtIndex:(NSUInteger)index
{
   return index < count ? items[index] : nil;
}

@end

@implementation NSURL

+ (id)fileURLWithPath:(NSString *)p
{
   NSURL *url = [[self alloc] init];
   url->path = [p retain];
   return [url autorelease];
}

- (void)dealloc
{
   [path release];
   [super dealloc];
}

- (NSString *)path
{
   return path;
}

- (const char *)fileSystemRepresentation
{
   return [path UTF8String];
}

@end
