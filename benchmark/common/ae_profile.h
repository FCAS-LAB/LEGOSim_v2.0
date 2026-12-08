#pragma once
// Identical workload parameters for LEGOSim v2.0 and LEGOSim; AE_LOAD changes real work.
#ifndef AE_LOAD
#define AE_LOAD 1
#endif
#define AE_REPRO 1
#define AE_MLP_HIDDEN (96 * ((AE_LOAD + 1) / 2))
#define AE_GPUS 24
#define AE_GPU_COORDS {{0,1},{0,2},{0,3},{0,4},{1,0},{1,1},{1,2},{1,3},{1,4},{2,0},{2,1},{2,2},{2,3},{2,4},{3,0},{3,1},{3,2},{3,3},{3,4},{4,0},{4,1},{4,2},{4,3},{4,4}}
#define AE_PDE_DIM 5
#define AE_RESNET_LANES 5
#define AE_RESNET_BATCH (16 * AE_LOAD)
#define AE_MOE_GROUPS 8
#define AE_MOE_EXPERTS_PER_GROUP 1
#define AE_MOE_BATCH (96 * AE_LOAD)
