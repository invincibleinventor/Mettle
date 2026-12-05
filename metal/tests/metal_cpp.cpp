/*
 * Copyright © 2026 invincibleinventor
 * SPDX-License-Identifier: MIT
 */

#define NS_PRIVATE_IMPLEMENTATION
#define MTL_PRIVATE_IMPLEMENTATION

#include <Foundation/Foundation.hpp>
#include <Metal/Metal.hpp>

#include <atomic>
#include <cstdio>
#include <vector>

int
main(int argc, char **argv)
{
   if (argc != 2) {
      std::fprintf(stderr, "usage: %s mlx.metallib\n", argv[0]);
      return 2;
   }

   NS::AutoreleasePool *pool = NS::AutoreleasePool::alloc()->init();

   MTL::Device *device = MTL::CreateSystemDefaultDevice();
   if (!device) {
      std::fprintf(stderr, "no device\n");
      return 1;
   }
   std::printf("%s (%s)\n", device->name()->utf8String(),
               device->architecture()->name()->utf8String());

   NS::Error *error = nullptr;
   MTL::Library *library =
      device->newLibrary(NS::String::string(argv[1], NS::UTF8StringEncoding), &error);
   if (!library) {
      std::fprintf(stderr, "%s\n", error->localizedDescription()->utf8String());
      return 1;
   }

   MTL::Function *function =
      library->newFunction(NS::String::string("vv_Addfloat32", NS::UTF8StringEncoding));
   MTL::ComputePipelineState *pipeline = device->newComputePipelineState(function, &error);
   if (!pipeline) {
      std::fprintf(stderr, "%s\n", error->localizedDescription()->utf8String());
      return 1;
   }

   const uint32_t n = 1000003;
   MTL::Buffer *a = device->newBuffer(n * 4, MTL::ResourceStorageModeShared);
   MTL::Buffer *b = device->newBuffer(n * 4, MTL::ResourceStorageModeShared);
   MTL::Buffer *c = device->newBuffer(n * 4, MTL::ResourceStorageModeShared);
   float *pa = static_cast<float *>(a->contents());
   float *pb = static_cast<float *>(b->contents());
   float *pc = static_cast<float *>(c->contents());
   for (uint32_t i = 0; i < n; i++) {
      pa[i] = float(i);
      pb[i] = 0.5f * float(i);
      pc[i] = -1.0f;
   }

   MTL::SharedEvent *event = device->newSharedEvent();
   MTL::CommandQueue *queue = device->newCommandQueue();
   MTL::CommandBuffer *cmd = queue->commandBufferWithUnretainedReferences();
   MTL::ComputeCommandEncoder *enc = cmd->computeCommandEncoder(MTL::DispatchTypeConcurrent);
   enc->setComputePipelineState(pipeline);
   enc->setBuffer(a, 0, 0);
   enc->setBuffer(b, 0, 1);
   enc->setBuffer(c, 0, 2);
   enc->setBytes(&n, sizeof(n), 3);
   enc->dispatchThreads(MTL::Size(n, 1, 1),
                        MTL::Size(pipeline->maxTotalThreadsPerThreadgroup(), 1, 1));
   enc->endEncoding();
   cmd->encodeSignalEvent(event, 7);

   std::atomic<bool> handled{false};
   cmd->addCompletedHandler([&](MTL::CommandBuffer *done) {
      handled = done->status() == MTL::CommandBufferStatusCompleted;
   });
   cmd->commit();
   cmd->waitUntilCompleted();
   bool signaled = event->waitUntilSignaledValue(7, 1000);

   uint32_t bad = 0;
   for (uint32_t i = 0; i < n; i++)
      bad += pc[i] != pa[i] + pb[i];

   std::printf("%u of %u correct, handler %s, event %s, threads per group %lu, simd %lu\n",
               n - bad, n, handled ? "ran" : "missing", signaled ? "signaled" : "missing",
               (unsigned long)pipeline->maxTotalThreadsPerThreadgroup(),
               (unsigned long)pipeline->threadExecutionWidth());

   a->release();
   b->release();
   c->release();
   event->release();
   queue->release();
   pipeline->release();
   function->release();
   library->release();
   pool->release();
   return bad || !handled || !signaled;
}
