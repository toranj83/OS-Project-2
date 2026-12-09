#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

int run_stage1(int path_read_fd, int to_stage2_fd);
int run_stage2(int from_stage1_fd, int to_stage3_fd);
int run_stage3(int from_stage2_fd, int to_main_fd,
               std::size_t window_size, unsigned worker_limit);

// Pure helpers (exposed so tests can call them directly).

// Min-Max normalization over the whole array, in place.
// Returns false if the result is not finite or leaves [0,1] by more than 1e-12.
bool normalize_array(std::vector<double>& x);

// Outlier correction of ONE window using only that window's healthy samples.
// Replacements are based on the original values/mask, never on corrected values.
std::vector<double> correct_window(const double* values,
                                   const std::uint8_t* mask,
                                   std::size_t window_size);