#ifndef MODEL_BENCH_H_
#define MODEL_BENCH_H_

#ifdef __cplusplus
extern "C" {
#endif

// Run every embedded model over the embedded test images (100 per class) and print:
// confusion matrix, per-layer time, accuracy, classification / full-frame time, FPS, resources.
void model_bench_run_all(void);

#ifdef __cplusplus
}
#endif

#endif  // MODEL_BENCH_H_
