/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <Block.h>

#include "objects.h"

enum command_kind {
   COMMAND_PIPELINE,
   COMMAND_BUFFER,
   COMMAND_BYTES,
   COMMAND_THREADGROUP_MEMORY,
   COMMAND_THREADGROUPS,
   COMMAND_THREADS,
   COMMAND_WAIT,
   COMMAND_SIGNAL,
};

struct command {
   enum command_kind kind;
   unsigned index;
   union {
      MettlePipeline *pipeline;
      struct {
         MettleBuffer *buffer;
         NSUInteger offset;
      } buffer;
      struct {
         size_t offset;
         NSUInteger length;
      } bytes;
      NSUInteger length;
      struct {
         MTLSize grid, group;
      } size;
      struct {
         MettleSharedEvent *event;
         uint64_t value;
      } event;
   };
};

typedef void (^handler_block)(id);

@class MettleCommandQueue;

@interface MettleCommandBuffer : NSObject {
@public
   MettleCommandQueue *queue;
   struct command *commands;
   unsigned num_commands, cap_commands;
   uint8_t *bytes;
   size_t num_bytes, cap_bytes;
   handler_block *handlers;
   unsigned num_handlers;
   struct command *signals;
   unsigned num_signals;
   struct mettle_fence *fence;
   NSError *error;
   NSUInteger status;
   bool done;
   pthread_mutex_t lock;
   pthread_cond_t cond;
   MettleCommandBuffer *next;
   NSString *label;
}
- (void)record:(struct command)c;
- (size_t)storeBytes:(const void *)data length:(NSUInteger)length;
@end

@interface MettleCommandQueue : NSObject {
@public
   MettleDevice *device;
   struct mettle_commands *commands;
   pthread_mutex_t lock;
   pthread_cond_t submit_cond, complete_cond;
   MettleCommandBuffer *submit_head, *submit_tail;
   MettleCommandBuffer *complete_head, *complete_tail;
   pthread_t submitter, completer;
   bool exiting;
   NSString *label;
}
- (id)initWithDevice:(MettleDevice *)device;
- (void)enqueue:(MettleCommandBuffer *)cb;
@end

@interface MettleComputeEncoder : NSObject {
@public
   MettleCommandBuffer *buffer;
}
@end

@implementation MettleSharedEvent

- (void)dealloc
{
   pthread_mutex_destroy(&lock);
   pthread_cond_destroy(&cond);
   [device release];
   [label release];
   [super dealloc];
}

- (uint64_t)signaledValue
{
   pthread_mutex_lock(&lock);
   uint64_t v = value;
   pthread_mutex_unlock(&lock);
   return v;
}

- (void)setSignaledValue:(uint64_t)v
{
   pthread_mutex_lock(&lock);
   if (v > value)
      value = v;
   pthread_cond_broadcast(&cond);
   pthread_mutex_unlock(&lock);
}

- (BOOL)waitUntilSignaledValue:(uint64_t)v timeoutMS:(uint64_t)ms
{
   struct timespec deadline;
   clock_gettime(CLOCK_REALTIME, &deadline);
   bool forever = ms == UINT64_MAX || ms > (uint64_t)365 * 24 * 3600 * 1000;
   if (!forever) {
      deadline.tv_sec += ms / 1000;
      deadline.tv_nsec += (long)(ms % 1000) * 1000000;
      if (deadline.tv_nsec >= 1000000000) {
         deadline.tv_sec++;
         deadline.tv_nsec -= 1000000000;
      }
   }

   pthread_mutex_lock(&lock);
   while (value < v) {
      if (forever) {
         pthread_cond_wait(&cond, &lock);
      } else if (pthread_cond_timedwait(&cond, &lock, &deadline) == ETIMEDOUT) {
         break;
      }
   }
   BOOL reached = value >= v;
   pthread_mutex_unlock(&lock);
   return reached;
}

- (id)device
{
   return device;
}

- (void)setLabel:(NSString *)l
{
   [l retain];
   [label release];
   label = l;
}

- (NSString *)label
{
   return label;
}

@end

static void
release_command(struct command *c)
{
   switch (c->kind) {
   case COMMAND_PIPELINE:
      [c->pipeline release];
      break;
   case COMMAND_BUFFER:
      [c->buffer.buffer release];
      break;
   case COMMAND_WAIT:
   case COMMAND_SIGNAL:
      [c->event.event release];
      break;
   default:
      break;
   }
}

@implementation MettleCommandBuffer

- (id)initWithQueue:(MettleCommandQueue *)q
{
   queue = [q retain];
   pthread_mutex_init(&lock, NULL);
   pthread_cond_init(&cond, NULL);
   return self;
}

- (void)dealloc
{
   for (unsigned i = 0; i < num_commands; i++)
      release_command(&commands[i]);
   for (unsigned i = 0; i < num_signals; i++)
      release_command(&signals[i]);
   for (unsigned i = 0; i < num_handlers; i++)
      Block_release(handlers[i]);
   free(commands);
   free(bytes);
   free(signals);
   free(handlers);
   if (fence)
      mettle_fence_destroy(queue->device->dev, fence);
   pthread_mutex_destroy(&lock);
   pthread_cond_destroy(&cond);
   [error release];
   [label release];
   [queue release];
   [super dealloc];
}

- (void)record:(struct command)c
{
   if (num_commands == cap_commands) {
      cap_commands = cap_commands ? cap_commands * 2 : 64;
      commands = realloc(commands, cap_commands * sizeof(*commands));
   }
   commands[num_commands++] = c;
}

- (size_t)storeBytes:(const void *)data length:(NSUInteger)length
{
   size_t offset = (num_bytes + 15) & ~(size_t)15;
   if (offset + length > cap_bytes) {
      size_t cap = cap_bytes ? cap_bytes * 2 : 4096;
      while (cap < offset + length)
         cap *= 2;
      bytes = realloc(bytes, cap);
      cap_bytes = cap;
   }
   memcpy(bytes + offset, data, length);
   num_bytes = offset + length;
   return offset;
}

- (id)computeCommandEncoder
{
   MettleComputeEncoder *e = [[MettleComputeEncoder alloc] init];
   e->buffer = [self retain];
   return [e autorelease];
}

- (id)computeCommandEncoderWithDispatchType:(NSUInteger)type
{
   (void)type;
   return [self computeCommandEncoder];
}

- (id)computeCommandEncoderWithDescriptor:(id)desc
{
   (void)desc;
   return [self computeCommandEncoder];
}

- (void)encodeSignalEvent:(MettleSharedEvent *)event value:(uint64_t)value
{
   [self record:(struct command){
      .kind = COMMAND_SIGNAL,
      .event = {[event retain], value},
   }];
}

- (void)encodeWaitForEvent:(MettleSharedEvent *)event value:(uint64_t)value
{
   [self record:(struct command){
      .kind = COMMAND_WAIT,
      .event = {[event retain], value},
   }];
}

- (void)addCompletedHandler:(handler_block)block
{
   handlers = realloc(handlers, (num_handlers + 1) * sizeof(*handlers));
   handlers[num_handlers++] = Block_copy(block);
}

- (void)addScheduledHandler:(handler_block)block
{
   (void)block;
}

- (void)enqueue
{
}

- (void)commit
{
   status = MTLCommandBufferStatusCommitted;
   [queue enqueue:[self retain]];
}

- (void)waitUntilScheduled
{
}

- (void)waitUntilCompleted
{
   pthread_mutex_lock(&lock);
   while (!done)
      pthread_cond_wait(&cond, &lock);
   pthread_mutex_unlock(&lock);
}

- (NSUInteger)status
{
   return status;
}

- (NSError *)error
{
   return error;
}

- (id)commandQueue
{
   return queue;
}

- (id)device
{
   return queue->device;
}

- (double)GPUStartTime
{
   return 0;
}

- (double)GPUEndTime
{
   return 0;
}

- (void)setLabel:(NSString *)l
{
   [l retain];
   [label release];
   label = l;
}

- (NSString *)label
{
   return label;
}

@end

@implementation MettleComputeEncoder

- (void)dealloc
{
   [buffer release];
   [super dealloc];
}

- (void)setComputePipelineState:(MettlePipeline *)p
{
   [buffer record:(struct command){.kind = COMMAND_PIPELINE, .pipeline = [p retain]}];
}

- (void)setBuffer:(MettleBuffer *)b offset:(NSUInteger)offset atIndex:(NSUInteger)index
{
   [buffer record:(struct command){
      .kind = COMMAND_BUFFER,
      .index = (unsigned)index,
      .buffer = {[b retain], offset},
   }];
}

- (void)setBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index
{
   for (unsigned i = buffer->num_commands; i-- > 0;) {
      struct command *c = &buffer->commands[i];
      if (c->kind == COMMAND_BUFFER && c->index == index) {
         [self setBuffer:c->buffer.buffer offset:offset atIndex:index];
         return;
      }
   }
}

- (void)setBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index
{
   [buffer record:(struct command){
      .kind = COMMAND_BYTES,
      .index = (unsigned)index,
      .bytes = {[buffer storeBytes:bytes length:length], length},
   }];
}

- (void)setThreadgroupMemoryLength:(NSUInteger)length atIndex:(NSUInteger)index
{
   [buffer record:(struct command){
      .kind = COMMAND_THREADGROUP_MEMORY,
      .index = (unsigned)index,
      .length = length,
   }];
}

- (void)dispatchThreadgroups:(MTLSize)groups threadsPerThreadgroup:(MTLSize)threads
{
   [buffer record:(struct command){
      .kind = COMMAND_THREADGROUPS,
      .size = {groups, threads},
   }];
}

- (void)dispatchThreads:(MTLSize)grid threadsPerThreadgroup:(MTLSize)threads
{
   [buffer record:(struct command){
      .kind = COMMAND_THREADS,
      .size = {grid, threads},
   }];
}

- (void)memoryBarrierWithScope:(NSUInteger)scope
{
   (void)scope;
}

- (void)memoryBarrierWithResources:(const id *)resources count:(NSUInteger)count
{
   (void)resources;
   (void)count;
}

- (void)updateFence:(id)fence
{
   (void)fence;
}

- (void)waitForFence:(id)fence
{
   (void)fence;
}

- (void)useResource:(id)resource usage:(NSUInteger)usage
{
   (void)resource;
   (void)usage;
}

- (void)useResources:(const id *)resources count:(NSUInteger)count usage:(NSUInteger)usage
{
   (void)resources;
   (void)count;
   (void)usage;
}

- (void)endEncoding
{
}

- (void)setLabel:(NSString *)l
{
   (void)l;
}

@end

static struct mettle_size
size_of(MTLSize s)
{
   return (struct mettle_size){(uint32_t)s.width, (uint32_t)s.height, (uint32_t)s.depth};
}

static void
record_failure(MettleCommandBuffer *cb, struct mettle_device *dev)
{
   if (!cb->error)
      cb->error = [mettle_objc_error("%s", mettle_error(dev)) retain];
}

static void
replay(MettleCommandQueue *q, MettleCommandBuffer *cb)
{
   struct mettle_commands *cmd = q->commands;
   struct mettle_device *dev = q->device->dev;

   for (unsigned i = 0; i < cb->num_commands; i++) {
      struct command *c = &cb->commands[i];
      bool ok = true;

      switch (c->kind) {
      case COMMAND_PIPELINE:
         mettle_set_pipeline(cmd, c->pipeline ? c->pipeline->pipeline : NULL);
         break;
      case COMMAND_BUFFER:
         if (c->buffer.buffer)
            mettle_set_buffer(cmd, c->buffer.buffer->buf, c->buffer.offset, c->index);
         break;
      case COMMAND_BYTES:
         ok = mettle_set_bytes(cmd, cb->bytes + c->bytes.offset, c->bytes.length, c->index);
         break;
      case COMMAND_THREADGROUP_MEMORY:
         ok = mettle_set_threadgroup_memory(cmd, c->length, c->index);
         break;
      case COMMAND_THREADGROUPS:
         ok = mettle_dispatch_threadgroups(cmd, size_of(c->size.grid), size_of(c->size.group));
         break;
      case COMMAND_THREADS:
         ok = mettle_dispatch_threads(cmd, size_of(c->size.grid), size_of(c->size.group));
         break;
      case COMMAND_WAIT:
         [c->event.event waitUntilSignaledValue:c->event.value timeoutMS:UINT64_MAX];
         break;
      case COMMAND_SIGNAL:
         cb->signals = realloc(cb->signals, (cb->num_signals + 1) * sizeof(*cb->signals));
         cb->signals[cb->num_signals++] = *c;
         c->kind = COMMAND_PIPELINE;
         c->pipeline = nil;
         break;
      }

      if (!ok)
         record_failure(cb, dev);
   }
}

static void *
submit_thread(void *data)
{
   MettleCommandQueue *q = data;

   for (;;) {
      pthread_mutex_lock(&q->lock);
      while (!q->submit_head && !q->exiting)
         pthread_cond_wait(&q->submit_cond, &q->lock);
      MettleCommandBuffer *cb = q->submit_head;
      if (cb) {
         q->submit_head = cb->next;
         if (!q->submit_head)
            q->submit_tail = nil;
         cb->next = nil;
      }
      pthread_mutex_unlock(&q->lock);

      if (!cb)
         return NULL;

      replay(q, cb);
      cb->fence = mettle_flush(q->commands);
      if (!cb->fence)
         record_failure(cb, q->device->dev);

      pthread_mutex_lock(&q->lock);
      if (q->complete_tail)
         q->complete_tail->next = cb;
      else
         q->complete_head = cb;
      q->complete_tail = cb;
      pthread_cond_signal(&q->complete_cond);
      pthread_mutex_unlock(&q->lock);
   }
}

static void *
complete_thread(void *data)
{
   MettleCommandQueue *q = data;

   for (;;) {
      pthread_mutex_lock(&q->lock);
      while (!q->complete_head && !(q->exiting && !q->submit_head))
         pthread_cond_wait(&q->complete_cond, &q->lock);
      MettleCommandBuffer *cb = q->complete_head;
      if (cb) {
         q->complete_head = cb->next;
         if (!q->complete_head)
            q->complete_tail = nil;
         cb->next = nil;
      }
      pthread_mutex_unlock(&q->lock);

      if (!cb)
         return NULL;

      if (cb->fence && !mettle_fence_wait(q->device->dev, cb->fence))
         record_failure(cb, q->device->dev);

      cb->status = cb->error ? MTLCommandBufferStatusError : MTLCommandBufferStatusCompleted;
      for (unsigned i = 0; i < cb->num_signals; i++)
         [cb->signals[i].event.event setSignaledValue:cb->signals[i].event.value];
      for (unsigned i = 0; i < cb->num_handlers; i++)
         cb->handlers[i](cb);

      pthread_mutex_lock(&cb->lock);
      cb->done = true;
      pthread_cond_broadcast(&cb->cond);
      pthread_mutex_unlock(&cb->lock);
      [cb release];
   }
}

@implementation MettleCommandQueue

- (id)initWithDevice:(MettleDevice *)d
{
   device = [d retain];
   commands = mettle_commands_create(d->dev);
   pthread_mutex_init(&lock, NULL);
   pthread_cond_init(&submit_cond, NULL);
   pthread_cond_init(&complete_cond, NULL);
   pthread_create(&submitter, NULL, submit_thread, self);
   pthread_create(&completer, NULL, complete_thread, self);
   return self;
}

- (void)dealloc
{
   pthread_mutex_lock(&lock);
   exiting = true;
   pthread_cond_broadcast(&submit_cond);
   pthread_cond_broadcast(&complete_cond);
   pthread_mutex_unlock(&lock);
   pthread_join(submitter, NULL);
   pthread_mutex_lock(&lock);
   pthread_cond_broadcast(&complete_cond);
   pthread_mutex_unlock(&lock);
   pthread_join(completer, NULL);

   mettle_commands_destroy(commands);
   pthread_mutex_destroy(&lock);
   pthread_cond_destroy(&submit_cond);
   pthread_cond_destroy(&complete_cond);
   [label release];
   [device release];
   [super dealloc];
}

- (void)enqueue:(MettleCommandBuffer *)cb
{
   pthread_mutex_lock(&lock);
   if (submit_tail)
      submit_tail->next = cb;
   else
      submit_head = cb;
   submit_tail = cb;
   pthread_cond_signal(&submit_cond);
   pthread_mutex_unlock(&lock);
}

- (id)commandBuffer
{
   return [[[MettleCommandBuffer alloc] initWithQueue:self] autorelease];
}

- (id)commandBufferWithUnretainedReferences
{
   return [self commandBuffer];
}

- (id)commandBufferWithDescriptor:(id)desc
{
   (void)desc;
   return [self commandBuffer];
}

- (void)addResidencySet:(id)set
{
   (void)set;
}

- (void)addResidencySets:(const id *)sets count:(NSUInteger)count
{
   (void)sets;
   (void)count;
}

- (void)removeResidencySet:(id)set
{
   (void)set;
}

- (void)removeResidencySets:(const id *)sets count:(NSUInteger)count
{
   (void)sets;
   (void)count;
}

- (id)device
{
   return device;
}

- (void)setLabel:(NSString *)l
{
   [l retain];
   [label release];
   label = l;
}

- (NSString *)label
{
   return label;
}

@end
