/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "objects.h"

#define MAX_CONSTANTS 256

@class MettleCommandQueue;
@class MettleLibrary;

@interface MettleCommandQueue : NSObject
- (id)initWithDevice:(MettleDevice *)device;
@end

@interface MettleArchitecture : NSObject {
@public
   NSString *name;
}
@end

@implementation MettleArchitecture

- (void)dealloc
{
   [name release];
   [super dealloc];
}

- (NSString *)name
{
   return name;
}

@end

@interface MTLFunctionConstantValues : NSObject {
@public
   struct mettle_constant constants[MAX_CONSTANTS];
   unsigned count;
}
@end

@implementation MTLFunctionConstantValues

static unsigned
type_size(NSUInteger type)
{
   switch (type) {
   case MTLDataTypeBool:
   case MTLDataTypeChar:
   case MTLDataTypeUChar:
      return 1;
   case MTLDataTypeHalf:
   case MTLDataTypeShort:
   case MTLDataTypeUShort:
   case MTLDataTypeBFloat:
      return 2;
   case MTLDataTypeFloat:
   case MTLDataTypeInt:
   case MTLDataTypeUInt:
      return 4;
   case MTLDataTypeLong:
   case MTLDataTypeULong:
   case MTLDataTypeInt2:
   case MTLDataTypeUInt2:
      return 8;
   default:
      return 0;
   }
}

- (void)setConstantValue:(const void *)value type:(NSUInteger)type atIndex:(NSUInteger)index
{
   unsigned size = type_size(type);
   if (!size) {
      fprintf(stderr, "Mettle: function constant %lu has data type %lu, which is not supported\n",
              index, type);
      abort();
   }

   uint64_t bits = 0;
   memcpy(&bits, value, size);

   for (unsigned i = 0; i < count; i++) {
      if (constants[i].index == index) {
         constants[i].bits = bits;
         return;
      }
   }
   if (count < MAX_CONSTANTS)
      constants[count++] = (struct mettle_constant){(unsigned)index, bits};
}

- (void)setConstantValues:(const void *)values type:(NSUInteger)type withRange:(NSRange)range
{
   unsigned size = type_size(type);
   for (NSUInteger i = 0; i < range.length; i++)
      [self setConstantValue:(const char *)values + i * size type:type
                     atIndex:range.location + i];
}

- (void)reset
{
   count = 0;
}

@end

@interface MTLCompileOptions : NSObject {
   BOOL fast_math;
   NSInteger math_mode;
   NSUInteger language_version;
}
@end

@implementation MTLCompileOptions

- (void)setFastMathEnabled:(BOOL)on
{
   fast_math = on;
}

- (BOOL)fastMathEnabled
{
   return fast_math;
}

- (void)setMathMode:(NSInteger)mode
{
   math_mode = mode;
}

- (NSInteger)mathMode
{
   return math_mode;
}

- (void)setLanguageVersion:(NSUInteger)version
{
   language_version = version;
}

- (NSUInteger)languageVersion
{
   return language_version;
}

- (void)setPreserveInvariance:(BOOL)on
{
   (void)on;
}

- (void)setPreprocessorMacros:(id)macros
{
   (void)macros;
}

@end

@interface MTLFunctionDescriptor : NSObject {
@public
   NSString *name;
   NSString *specialized_name;
   MTLFunctionConstantValues *values;
}
@end

@implementation MTLFunctionDescriptor

+ (id)functionDescriptor
{
   return [[[self alloc] init] autorelease];
}

- (void)dealloc
{
   [name release];
   [specialized_name release];
   [values release];
   [super dealloc];
}

- (void)setName:(NSString *)n
{
   [n retain];
   [name release];
   name = n;
}

- (NSString *)name
{
   return name;
}

- (void)setSpecializedName:(NSString *)n
{
   [n retain];
   [specialized_name release];
   specialized_name = n;
}

- (NSString *)specializedName
{
   return specialized_name;
}

- (void)setConstantValues:(MTLFunctionConstantValues *)v
{
   [v retain];
   [values release];
   values = v;
}

- (MTLFunctionConstantValues *)constantValues
{
   return values;
}

- (void)setOptions:(NSUInteger)options
{
   (void)options;
}

@end

@interface MTLLinkedFunctions : NSObject {
   NSArray *functions;
}
@end

@implementation MTLLinkedFunctions

+ (id)linkedFunctions
{
   return [[[self alloc] init] autorelease];
}

- (void)dealloc
{
   [functions release];
   [super dealloc];
}

- (void)setFunctions:(NSArray *)f
{
   [f retain];
   [functions release];
   functions = f;
}

- (NSArray *)functions
{
   return functions;
}

- (void)setPrivateFunctions:(NSArray *)f
{
   [self setFunctions:f];
}

- (void)setBinaryFunctions:(NSArray *)f
{
   (void)f;
}

@end

@interface MettleLibrary : NSObject {
@public
   MettleDevice *device;
   struct mettle_library *lib;
   NSString *label;
}
@end

@interface MettleFunction : NSObject {
@public
   MettleLibrary *library;
   NSString *name;
   struct mettle_constant constants[MAX_CONSTANTS];
   unsigned num_constants;
   NSString *label;
}
@end

@implementation MettleFunction

- (void)dealloc
{
   [library release];
   [name release];
   [label release];
   [super dealloc];
}

- (NSString *)name
{
   return name;
}

- (id)device
{
   return library->device;
}

- (NSUInteger)functionType
{
   return 3;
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

@implementation MettleLibrary

- (void)dealloc
{
   mettle_library_destroy(lib);
   [device release];
   [label release];
   [super dealloc];
}

- (BOOL)hasFunction:(const char *)n
{
   unsigned count = mettle_library_function_count(lib);
   for (unsigned i = 0; i < count; i++) {
      if (!strcmp(mettle_library_function_name(lib, i), n))
         return YES;
   }
   return NO;
}

- (MettleFunction *)functionNamed:(NSString *)n
                        constants:(MTLFunctionConstantValues *)values
                            error:(NSError **)error
{
   if (!n || ![self hasFunction:[n UTF8String]]) {
      if (error)
         *error = mettle_objc_error("the library has no function named %s",
                                    n ? [n UTF8String] : "(nil)");
      return nil;
   }

   MettleFunction *f = [[MettleFunction alloc] init];
   f->library = [self retain];
   f->name = [n retain];
   if (values) {
      memcpy(f->constants, values->constants, values->count * sizeof(struct mettle_constant));
      f->num_constants = values->count;
   }
   return f;
}

- (id)newFunctionWithName:(NSString *)n
{
   return [self functionNamed:n constants:nil error:NULL];
}

- (id)newFunctionWithName:(NSString *)n
           constantValues:(MTLFunctionConstantValues *)values
                    error:(NSError **)error
{
   return [self functionNamed:n constants:values error:error];
}

- (id)newFunctionWithDescriptor:(MTLFunctionDescriptor *)desc error:(NSError **)error
{
   return [self functionNamed:desc->name constants:desc->values error:error];
}

- (NSArray *)functionNames
{
   unsigned count = mettle_library_function_count(lib);
   id *names = malloc(count * sizeof(id));
   for (unsigned i = 0; i < count; i++)
      names[i] = [NSString stringWithUTF8String:mettle_library_function_name(lib, i)];
   NSArray *array = [NSArray arrayWithObjects:names count:count];
   free(names);
   return array;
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

@interface MTLComputePipelineDescriptor : NSObject {
@public
   MettleFunction *function;
   NSString *label;
   MTLLinkedFunctions *linked;
}
@end

@implementation MTLComputePipelineDescriptor

- (void)dealloc
{
   [function release];
   [label release];
   [linked release];
   [super dealloc];
}

- (void)setComputeFunction:(MettleFunction *)f
{
   [f retain];
   [function release];
   function = f;
}

- (MettleFunction *)computeFunction
{
   return function;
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

- (void)setLinkedFunctions:(MTLLinkedFunctions *)l
{
   [l retain];
   [linked release];
   linked = l;
}

- (MTLLinkedFunctions *)linkedFunctions
{
   return linked;
}

- (void)setMaxTotalThreadsPerThreadgroup:(NSUInteger)n
{
   (void)n;
}

- (void)setThreadGroupSizeIsMultipleOfThreadExecutionWidth:(BOOL)on
{
   (void)on;
}

- (void)setSupportIndirectCommandBuffers:(BOOL)on
{
   (void)on;
}

@end

@implementation MettlePipeline

- (void)dealloc
{
   mettle_pipeline_destroy(pipeline);
   [device release];
   [label release];
   [super dealloc];
}

- (NSUInteger)maxTotalThreadsPerThreadgroup
{
   return mettle_pipeline_max_threads(pipeline);
}

- (NSUInteger)threadExecutionWidth
{
   return mettle_pipeline_simd_width(pipeline);
}

- (NSUInteger)staticThreadgroupMemoryLength
{
   return 0;
}

- (id)device
{
   return device;
}

- (NSString *)label
{
   return label;
}

@end

@implementation MettleBuffer

- (void)dealloc
{
   atomic_fetch_sub(&device->allocated, length);
   mettle_buffer_destroy(buf);
   [device release];
   [label release];
   [super dealloc];
}

- (void *)contents
{
   return mettle_buffer_contents(buf);
}

- (NSUInteger)length
{
   return length;
}

- (NSUInteger)allocatedSize
{
   return length;
}

- (id)heap
{
   return nil;
}

- (NSUInteger)setPurgeableState:(NSUInteger)state
{
   (void)state;
   return 2;
}

- (NSUInteger)resourceOptions
{
   return options;
}

- (NSUInteger)storageMode
{
   return (options >> 4) & 0xf;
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

- (void)didModifyRange:(NSRange)range
{
   (void)range;
}

@end

@interface MettleHeap : NSObject {
@public
   MettleDevice *device;
   NSUInteger size;
}
@end

@implementation MettleHeap

- (void)dealloc
{
   [device release];
   [super dealloc];
}

- (id)newBufferWithLength:(NSUInteger)length options:(NSUInteger)options
{
   (void)length;
   (void)options;
   return nil;
}

- (NSUInteger)size
{
   return size;
}

- (NSUInteger)usedSize
{
   return 0;
}

- (NSUInteger)currentAllocatedSize
{
   return 0;
}

- (NSUInteger)setPurgeableState:(NSUInteger)state
{
   (void)state;
   return 2;
}

- (void)setLabel:(NSString *)l
{
   (void)l;
}

@end

@interface MTLHeapDescriptor : NSObject {
@public
   NSUInteger size;
}
@end

@implementation MTLHeapDescriptor

- (void)setSize:(NSUInteger)s
{
   size = s;
}

- (NSUInteger)size
{
   return size;
}

- (void)setStorageMode:(NSUInteger)m
{
   (void)m;
}

- (void)setResourceOptions:(NSUInteger)o
{
   (void)o;
}

- (void)setHazardTrackingMode:(NSUInteger)m
{
   (void)m;
}

- (void)setCpuCacheMode:(NSUInteger)m
{
   (void)m;
}

- (void)setType:(NSInteger)t
{
   (void)t;
}

@end

@interface MettleResidencySet : NSObject
@end

@implementation MettleResidencySet

- (void)addAllocation:(id)a
{
   (void)a;
}

- (void)addAllocations:(const id *)a count:(NSUInteger)n
{
   (void)a;
   (void)n;
}

- (void)removeAllocation:(id)a
{
   (void)a;
}

- (void)removeAllocations:(const id *)a count:(NSUInteger)n
{
   (void)a;
   (void)n;
}

- (void)removeAllAllocations
{
}

- (void)commit
{
}

- (void)requestResidency
{
}

- (void)endResidency
{
}

- (uint64_t)allocatedSize
{
   return 0;
}

@end

@interface MTLResidencySetDescriptor : NSObject
@end

@implementation MTLResidencySetDescriptor

- (void)setInitialCapacity:(NSUInteger)n
{
   (void)n;
}

- (void)setLabel:(NSString *)l
{
   (void)l;
}

@end

@interface MettleFence : NSObject
@end

@implementation MettleFence

- (void)setLabel:(NSString *)l
{
   (void)l;
}

@end

static MettleDevice *shared_device;
static pthread_once_t shared_once = PTHREAD_ONCE_INIT;

static NSString *
architecture_name(const char *device_name)
{
   char arch[64] = "applegpu_";
   const char *open = device_name ? strchr(device_name, '(') : NULL;
   size_t n = strlen(arch);

   if (open) {
      for (const char *p = open + 1; *p && *p != ' ' && *p != ')' && n + 1 < sizeof(arch); p++)
         arch[n++] = (char)tolower((unsigned char)*p);
   }
   arch[n] = 0;
   return [[NSString stringWithUTF8String:arch] retain];
}

static void
create_shared_device(void)
{
   struct mettle_device *dev = mettle_device_create();
   if (!dev) {
      fprintf(stderr, "Mettle: %s\n", mettle_error(NULL));
      return;
   }

   MettleDevice *d = [[MettleDevice alloc] init];
   d->dev = dev;
   d->name = [[NSString stringWithUTF8String:mettle_device_name(dev)] retain];
   d->arch = architecture_name(mettle_device_name(dev));
   shared_device = d;
}

static uint64_t
physical_memory(void)
{
   return (uint64_t)sysconf(_SC_PHYS_PAGES) * (uint64_t)sysconf(_SC_PAGESIZE);
}

@implementation MettleDevice

+ (MettleDevice *)shared
{
   pthread_once(&shared_once, create_shared_device);
   return shared_device;
}

- (void)release
{
   if (self != shared_device)
      [super release];
}

- (NSString *)name
{
   return name;
}

- (id)architecture
{
   MettleArchitecture *a = [[MettleArchitecture alloc] init];
   a->name = [arch retain];
   return [a autorelease];
}

- (NSUInteger)maxBufferLength
{
   return UINT32_MAX;
}

- (uint64_t)recommendedMaxWorkingSetSize
{
   return physical_memory() / 4 * 3;
}

- (NSUInteger)currentAllocatedSize
{
   return atomic_load(&allocated);
}

- (BOOL)hasUnifiedMemory
{
   return YES;
}

- (uint64_t)registryID
{
   return 1;
}

- (NSUInteger)maxThreadgroupMemoryLength
{
   return 32768;
}

- (BOOL)supportsFamily:(NSInteger)family
{
   switch (family) {
   case 1001: case 1002: case 1003: case 1004: case 1005:
   case 1006: case 1007: case 1008: case 1009:
   case 2002: case 3001: case 3002: case 3003:
      return YES;
   default:
      return NO;
   }
}

- (id)newBufferWithLength:(NSUInteger)length options:(NSUInteger)options
{
   if (length > UINT32_MAX)
      return nil;

   struct mettle_buffer *b = mettle_buffer_create(dev, length ? length : 1);
   if (!b)
      return nil;

   MettleBuffer *buffer = [[MettleBuffer alloc] init];
   buffer->device = [self retain];
   buffer->buf = b;
   buffer->length = length;
   buffer->options = options;
   atomic_fetch_add(&allocated, length);
   return buffer;
}

- (id)newBufferWithBytes:(const void *)bytes length:(NSUInteger)length options:(NSUInteger)options
{
   MettleBuffer *buffer = [self newBufferWithLength:length options:options];
   if (buffer && length)
      memcpy(mettle_buffer_contents(buffer->buf), bytes, length);
   return buffer;
}

- (id)newCommandQueue
{
   return [[MettleCommandQueue alloc] initWithDevice:self];
}

- (id)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)n
{
   (void)n;
   return [self newCommandQueue];
}

- (id)libraryFromPath:(const char *)path error:(NSError **)error
{
   FILE *f = fopen(path, "rb");
   if (!f) {
      if (error)
         *error = mettle_objc_error("cannot open %s", path);
      return nil;
   }

   fseek(f, 0, SEEK_END);
   long size = ftell(f);
   fseek(f, 0, SEEK_SET);
   void *data = size > 0 ? malloc(size) : NULL;
   bool ok = data && fread(data, 1, size, f) == (size_t)size;
   fclose(f);

   struct mettle_library *lib = ok ? mettle_library_create(dev, data, size) : NULL;
   free(data);
   if (!lib) {
      if (error)
         *error = mettle_objc_error("cannot load %s: %s", path,
                                    ok ? mettle_error(dev) : "read failed");
      return nil;
   }

   MettleLibrary *library = [[MettleLibrary alloc] init];
   library->device = [self retain];
   library->lib = lib;
   return library;
}

- (id)newLibraryWithFile:(NSString *)path error:(NSError **)error
{
   return [self libraryFromPath:[path UTF8String] error:error];
}

- (id)newLibraryWithURL:(NSURL *)url error:(NSError **)error
{
   return [self libraryFromPath:[url fileSystemRepresentation] error:error];
}

- (id)newLibraryWithSource:(NSString *)source
                   options:(MTLCompileOptions *)options
                     error:(NSError **)error
{
   bool fast = options && ([options fastMathEnabled] || [options mathMode] == 2);
   struct mettle_library *lib = mettle_library_create_from_source(dev, [source UTF8String], fast);
   if (!lib) {
      if (error)
         *error = mettle_objc_error("%s", mettle_error(dev));
      return nil;
   }

   MettleLibrary *library = [[MettleLibrary alloc] init];
   library->device = [self retain];
   library->lib = lib;
   return library;
}

- (id)pipelineForFunction:(MettleFunction *)f error:(NSError **)error
{
   if (!f) {
      if (error)
         *error = mettle_objc_error("a compute pipeline needs a function");
      return nil;
   }

   struct mettle_pipeline *p = mettle_pipeline_create_specialized(
      f->library->lib, [f->name UTF8String], f->constants, f->num_constants);
   if (!p) {
      if (error)
         *error = mettle_objc_error("%s", mettle_error(dev));
      return nil;
   }

   MettlePipeline *pipeline = [[MettlePipeline alloc] init];
   pipeline->device = [self retain];
   pipeline->pipeline = p;
   return pipeline;
}

- (id)newComputePipelineStateWithFunction:(MettleFunction *)f error:(NSError **)error
{
   return [self pipelineForFunction:f error:error];
}

- (id)newComputePipelineStateWithFunction:(MettleFunction *)f
                                  options:(NSUInteger)options
                               reflection:(id *)reflection
                                    error:(NSError **)error
{
   (void)options;
   if (reflection)
      *reflection = nil;
   return [self pipelineForFunction:f error:error];
}

- (id)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)desc
                                    options:(NSUInteger)options
                                 reflection:(id *)reflection
                                      error:(NSError **)error
{
   (void)options;
   if (reflection)
      *reflection = nil;
   MettlePipeline *p = [self pipelineForFunction:desc->function error:error];
   if (p)
      p->label = [desc->label retain];
   return p;
}

- (id)newFence
{
   return [[MettleFence alloc] init];
}

- (id)newEvent
{
   return [self newSharedEvent];
}

- (id)newSharedEvent
{
   MettleSharedEvent *e = [[MettleSharedEvent alloc] init];
   e->device = [self retain];
   pthread_mutex_init(&e->lock, NULL);
   pthread_cond_init(&e->cond, NULL);
   return e;
}

- (id)newHeapWithDescriptor:(MTLHeapDescriptor *)desc
{
   MettleHeap *heap = [[MettleHeap alloc] init];
   heap->device = [self retain];
   heap->size = desc->size;
   return heap;
}

- (id)newResidencySetWithDescriptor:(id)desc error:(NSError **)error
{
   (void)desc;
   if (error)
      *error = nil;
   return [[MettleResidencySet alloc] init];
}

@end

id
MTLCreateSystemDefaultDevice(void)
{
   return [MettleDevice shared];
}

id
MTLCopyAllDevices(void)
{
   MettleDevice *d = [MettleDevice shared];
   return d ? [[NSArray alloc] initWithObjects:&d count:1] : [[NSArray alloc] initWithObjects:NULL count:0];
}
