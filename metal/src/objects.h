/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#ifndef METTLE_OBJECTS_H
#define METTLE_OBJECTS_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <objc/runtime.h>

#include "mettle.h"

typedef unsigned long NSUInteger;
typedef long NSInteger;

typedef struct {
   NSUInteger width, height, depth;
} MTLSize;

typedef struct {
   NSUInteger location, length;
} NSRange;

enum {
   MTLCommandBufferStatusNotEnqueued = 0,
   MTLCommandBufferStatusEnqueued = 1,
   MTLCommandBufferStatusCommitted = 2,
   MTLCommandBufferStatusScheduled = 3,
   MTLCommandBufferStatusCompleted = 4,
   MTLCommandBufferStatusError = 5,
};

enum {
   MTLDataTypeFloat = 3,
   MTLDataTypeHalf = 16,
   MTLDataTypeInt = 29,
   MTLDataTypeInt2 = 30,
   MTLDataTypeUInt = 33,
   MTLDataTypeUInt2 = 34,
   MTLDataTypeShort = 37,
   MTLDataTypeUShort = 41,
   MTLDataTypeChar = 45,
   MTLDataTypeUChar = 49,
   MTLDataTypeBool = 53,
   MTLDataTypeLong = 81,
   MTLDataTypeULong = 85,
   MTLDataTypeBFloat = 121,
};

__attribute__((objc_root_class))
@interface NSObject {
   Class isa;
   atomic_long extra_refs;
}
+ (id)alloc;
+ (id)new;
+ (id)allocWithZone:(void *)zone;
+ (Class)class;
+ (BOOL)respondsToSelector:(SEL)sel;
+ (void)initialize;
- (id)init;
- (id)retain;
- (void)release;
- (id)autorelease;
- (NSUInteger)retainCount;
- (void)dealloc;
- (Class)class;
- (BOOL)respondsToSelector:(SEL)sel;
- (BOOL)isKindOfClass:(Class)cls;
- (NSUInteger)hash;
- (BOOL)isEqual:(id)other;
- (id)self;
@end

@interface NSString : NSObject {
   char *chars;
   NSUInteger len;
}
+ (id)string;
+ (id)stringWithString:(NSString *)other;
+ (id)stringWithUTF8String:(const char *)s;
+ (id)stringWithCString:(const char *)s encoding:(NSUInteger)encoding;
- (id)initWithBytes:(const char *)s length:(NSUInteger)n;
- (const char *)UTF8String;
- (const char *)cStringUsingEncoding:(NSUInteger)encoding;
- (const char *)fileSystemRepresentation;
- (NSUInteger)length;
- (BOOL)isEqualToString:(NSString *)other;
@end

@interface NSError : NSObject {
   NSString *message;
   NSInteger code;
}
+ (id)errorWithMessage:(const char *)message;
- (NSString *)localizedDescription;
- (NSInteger)code;
@end

@interface NSArray : NSObject {
   id *items;
   NSUInteger count;
}
+ (id)array;
+ (id)arrayWithObject:(id)object;
+ (id)arrayWithObjects:(const id *)objects count:(NSUInteger)n;
- (id)initWithObjects:(const id *)objects count:(NSUInteger)n;
- (NSUInteger)count;
- (id)objectAtIndex:(NSUInteger)index;
@end

@interface NSURL : NSObject {
   NSString *path;
}
+ (id)fileURLWithPath:(NSString *)path;
- (NSString *)path;
- (const char *)fileSystemRepresentation;
@end

@interface NSAutoreleasePool : NSObject {
   NSUInteger mark;
}
- (void)drain;
@end

@class MettleDevice;
@class MettleCommandBuffer;

@interface MettleSharedEvent : NSObject {
@public
   MettleDevice *device;
   uint64_t value;
   pthread_mutex_t lock;
   pthread_cond_t cond;
   NSString *label;
}
- (uint64_t)signaledValue;
- (void)setSignaledValue:(uint64_t)v;
- (BOOL)waitUntilSignaledValue:(uint64_t)v timeoutMS:(uint64_t)ms;
@end

@interface MettleBuffer : NSObject {
@public
   MettleDevice *device;
   struct mettle_buffer *buf;
   NSUInteger length;
   NSUInteger options;
   NSString *label;
}
@end

@interface MettlePipeline : NSObject {
@public
   MettleDevice *device;
   struct mettle_pipeline *pipeline;
   NSString *label;
}
@end

@interface MettleDevice : NSObject {
@public
   struct mettle_device *dev;
   NSString *name;
   NSString *arch;
   atomic_ulong allocated;
}
+ (MettleDevice *)shared;
@end

void mettle_objc_autorelease(id object);
NSError *mettle_objc_error(const char *fmt, ...);

#endif
