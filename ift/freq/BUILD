load("@rules_cc//cc:cc_library.bzl", "cc_library")
load("@rules_cc//cc:cc_test.bzl", "cc_test")

package(features = ["layering_check"])

cc_library(
    name = "common",
    srcs = ["probability_bound.cc"],
    hdrs = ["probability_bound.h"],
    visibility = ["//visibility:public"],
    deps = [
        "@abseil-cpp//absl/strings",
    ],
)

cc_library(
    name = "freq",
    srcs = [
        "bigram_probability_calculator.cc",
        "bigram_shared_base_evaluator.cc",
        "bigram_shared_base_evaluator.h",
        "unicode_frequencies.cc",
        "unigram_probability_calculator.cc",
    ],
    hdrs = [
        "bigram_probability_calculator.h",
        "probability_calculator.h",
        "segment_probability_cache.h",
        "unicode_frequencies.h",
        "unigram_probability_calculator.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        ":common",
        "//ift/common",
        "//ift/common:try",
        "//ift/encoder:common",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/container:inlined_vector",
        "@abseil-cpp//absl/functional:function_ref",
        "@abseil-cpp//absl/hash",
        "@abseil-cpp//absl/log",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/status:statusor",
        "@abseil-cpp//absl/strings",
        "@abseil-cpp//absl/types:span",
        "@harfbuzz",
    ],
)

cc_test(
    name = "unicode_frequencies_test",
    srcs = ["unicode_frequencies_test.cc"],
    deps = [
        ":freq",
        "//ift/common",
        "@abseil-cpp//absl/types:span",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "unigram_probability_calculator_test",
    srcs = ["unigram_probability_calculator_test.cc"],
    deps = [
        ":common",
        ":freq",
        "//ift/common",
        "//ift/encoder:common",
        "@abseil-cpp//absl/status",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "bigram_probability_calculator_test",
    srcs = ["bigram_probability_calculator_test.cc"],
    deps = [
        ":common",
        ":freq",
        "//ift/common",
        "//ift/encoder:common",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/types:span",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "bigram_shared_base_evaluator_test",
    srcs = [
        "bigram_shared_base_evaluator.h",
        "bigram_shared_base_evaluator_test.cc",
    ],
    deps = [
        ":common",
        ":freq",
        "//ift/common",
        "//ift/encoder:common",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/functional:function_ref",
        "@abseil-cpp//absl/types:span",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
        "@harfbuzz",
    ],
)

cc_library(
    name = "mock_probability_calculator",
    hdrs = ["mock_probability_calculator.h"],
    visibility = [
        "//ift/encoder:__pkg__",
    ],
    deps = [
        ":freq",
        "//ift/encoder:common",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/status:statusor",
    ],
)

cc_test(
    name = "segment_probability_cache_test",
    srcs = ["segment_probability_cache_test.cc"],
    deps = [
        ":common",
        ":freq",
        "//ift/common",
        "//ift/encoder:common",
        "@abseil-cpp//absl/status",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

