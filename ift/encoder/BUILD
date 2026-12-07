load("@rules_cc//cc:cc_library.bzl", "cc_library")
load("@rules_cc//cc:cc_test.bzl", "cc_test")

package(features = ["layering_check"])

cc_library(
    name = "encoder",
    srcs = [
        "closure_glyph_segmenter.cc",
        "compiler.cc",
        "unicode_range_compiler.cc",
    ],
    hdrs = [
        "closure_glyph_segmenter.h",
        "compiler.h",
        "unicode_range_compiler.h",
    ],
    visibility = [
        "//visibility:public",
    ],
    deps = [
        ":activation_condition",
        ":common",
        ":merge_strategy",
        ":segmentation_context",
        ":segmentation_info",
        "//ift",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:try",
        "//ift/config:auto_segmenter_config",
        "//ift/config:common_cc_proto",
        "//ift/config:segmentation_plan_cc_proto",
        "//ift/config:segmenter_config_cc_proto",
        "//ift/dep_graph:unicode_edges",
        "//ift/feature_registry",
        "//ift/freq",
        "//ift/freq:common",
        "//ift/proto",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/container:flat_hash_set",
        "@abseil-cpp//absl/container:node_hash_map",
        "@abseil-cpp//absl/log",
        "@abseil-cpp//absl/log:initialize",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/status:statusor",
        "@abseil-cpp//absl/strings",
        "@abseil-cpp//absl/strings:str_format",
        "@harfbuzz",
    ],
)

cc_library(
    name = "glyph_partition",
    srcs = [
        "glyph_partition.cc",
    ],
    hdrs = [
        "glyph_partition.h",
    ],
    visibility = [
        "//visibility:public",
    ],
    deps = [
        ":common",
        "//ift/common",
        "//ift/common:try",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/status:statusor",
        "@abseil-cpp//absl/strings",
        "@abseil-cpp//absl/strings:str_format",
        "@abseil-cpp//absl/types:span",
    ],
)

cc_library(
    name = "segmentation_context",
    srcs = [
        "all_pairs_merger.cc",
        "candidate_merge.cc",
        "dependency_closure.cc",
        "estimated_patch_size_cache.cc",
        "glyph_condition_set.cc",
        "glyph_groupings.cc",
        "merger.cc",
        "segmentation_context.cc",
        "woff2_patch_size_cache.cc",
    ],
    hdrs = [
        "all_pairs_merger.h",
        "candidate_merge.h",
        "condition_to_glyphs_index.h",
        "dependency_closure.h",
        "estimated_patch_size_cache.h",
        "glyph_condition_set.h",
        "glyph_groupings.h",
        "invalidation_set.h",
        "merger.h",
        "patch_size_cache.h",
        "segmentation_context.h",
        "woff2_patch_size_cache.h",
    ],
    visibility = [
        "//ift/config:__pkg__",
    ],
    deps = [
        ":activation_condition",
        ":common",
        ":glyph_partition",
        ":merge_strategy",
        ":segmentation_info",
        "//ift",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:try",
        "//ift/config:segmenter_config_cc_proto",
        "//ift/dep_graph",
        "//ift/dep_graph:unicode_edges",
        "//ift/feature_registry",
        "//ift/freq",
        "//ift/freq:common",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/container:flat_hash_set",
        "@abseil-cpp//absl/container:inlined_vector",
        "@abseil-cpp//absl/container:node_hash_map",
        "@abseil-cpp//absl/container:node_hash_set",
        "@abseil-cpp//absl/flags:flag",
        "@abseil-cpp//absl/hash",
        "@abseil-cpp//absl/log",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/status:statusor",
        "@abseil-cpp//absl/strings",
        "@abseil-cpp//absl/strings:str_format",
        "@abseil-cpp//absl/types:span",
        "@harfbuzz",
    ],
)

cc_library(
    name = "segmentation_info",
    srcs = [
        "glyph_closure_cache.cc",
        "initial_font.cc",
        "requested_segmentation_information.cc",
    ],
    hdrs = [
        "glyph_closure_cache.h",
        "init_subset_defaults.h",
        "initial_font.h",
        "requested_segmentation_information.h",
    ],
    visibility = [
        "//ift/config:__pkg__",
        "//ift/dep_graph:__pkg__",
    ],
    deps = [
        ":common",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:try",
        "//ift/dep_graph:unicode_edges",
        "//ift/feature_registry",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/status:statusor",
        "@harfbuzz",
    ],
)

cc_library(
    name = "activation_condition",
    srcs = [
        "activation_condition.cc",
        "entry_graph.cc",
        "glyph_segmentation.cc",
    ],
    hdrs = [
        "activation_condition.h",
        "entry_graph.h",
        "glyph_segmentation.h",
    ],
    visibility = [
        "//visibility:public",
    ],
    deps = [
        ":common",
        "//ift/common",
        "//ift/common:try",
        "//ift/config:segmentation_plan_cc_proto",
        "//ift/freq",
        "//ift/freq:common",
        "//ift/proto",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/container:flat_hash_set",
        "@abseil-cpp//absl/container:inlined_vector",
        "@abseil-cpp//absl/hash",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/status:statusor",
        "@abseil-cpp//absl/strings",
    ],
)

cc_library(
    name = "common",
    srcs = [
        "subset_definition.cc",
        "subsetter_settings.cc",
    ],
    hdrs = [
        "segment.h",
        "segment_list.h",
        "subset_definition.h",
        "subsetter_settings.h",
        "types.h",
    ],
    visibility = [
        "//visibility:public",
    ],
    deps = [
        "//ift/common",
        "//ift/common:try",
        "//ift/config:segmentation_plan_cc_proto",
        "//ift/freq:common",
        "//ift/proto",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/container:flat_hash_set",
        "@abseil-cpp//absl/types:span",
        "@harfbuzz",
    ],
)

cc_library(
    name = "merge_strategy",
    srcs = [
        "merge_strategy.cc",
    ],
    hdrs = [
        "merge_strategy.h",
    ],
    visibility = [
        "//visibility:public",
    ],
    deps = [
        "//ift/common:try",
        "//ift/freq",
        "@abseil-cpp//absl/status:status",
        "@abseil-cpp//absl/status:statusor",
        "@abseil-cpp//absl/types:span",
    ],
)

cc_test(
    name = "merge_strategy_test",
    size = "small",
    srcs = [
        "merge_strategy_test.cc",
    ],
    deps = [
        ":merge_strategy",
        "//ift/freq",
        "//ift/freq:mock_probability_calculator",
        "@abseil-cpp//absl/types:span",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)


cc_test(
    name = "compiler_test",
    size = "small",
    srcs = [
        "compiler_test.cc",
    ],
    data = [
        "//ift:testdata",
        "//ift/common:testdata",
    ],
    deps = [
        ":common",
        ":encoder",
        "//ift:test_segments",
        "//ift/client:fontations",
        "//ift/common",
        "//ift/common:test_font_loader",
        "//ift/proto",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/strings",
        "@abseil-cpp//absl/types:span",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
        "@harfbuzz",
    ],
)

cc_test(
    name = "unicode_range_compiler_test",
    size = "small",
    srcs = [
        "unicode_range_compiler_test.cc",
    ],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":common",
        ":encoder",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:test_font_loader",
        "//ift/config:config_compiler",
        "//ift/config:segmentation_plan_cc_proto",
        "@abseil-cpp//absl/status",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
        "@harfbuzz",
    ],
)

cc_test(
    name = "requested_segmentation_information_test",
    size = "small",
    srcs = [
        "requested_segmentation_information_test.cc",
    ],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":common",
        ":encoder",
        ":segmentation_info",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:test_font_loader",
        "//ift/freq:common",
        "@abseil-cpp//absl/status",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "segment_list_test",
    size = "small",
    srcs = [
        "segment_list_test.cc",
    ],
    deps = [
        ":common",
        "//ift/common",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "subset_definition_test",
    size = "small",
    srcs = [
        "subset_definition_test.cc",
    ],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":common",
        ":encoder",
        "//ift/common",
        "//ift/common:test_font_loader",
        "//ift/proto",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
        "@harfbuzz",
    ],
)

cc_test(
    name = "subsetter_settings_test",
    size = "small",
    srcs = [
        "subsetter_settings_test.cc",
    ],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":common",
        "//ift/common",
        "//ift/common:test_font_loader",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
        "@harfbuzz",
    ],
)

cc_test(
    name = "glyph_segmentation_test",
    size = "small",
    srcs = [
        "glyph_segmentation_test.cc",
    ],
    data = [
        "//ift:testdata",
        "//ift/common:testdata",
    ],
    deps = [
        ":activation_condition",
        ":common",
        ":encoder",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:test_font_loader",
        "//ift/freq",
        "//ift/proto",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
        "@protobuf",
    ],
)

cc_test(
    name = "closure_glyph_segmenter_test",
    size = "medium",
    srcs = [
        "closure_glyph_segmenter_test.cc",
    ],
    data = [
        "//ift:testdata",
        "//ift/common:testdata",
    ],
    deps = [
        ":activation_condition",
        ":common",
        ":encoder",
        ":merge_strategy",
        ":segmentation_context",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:test_font_loader",
        "//ift/common:try",
        "//ift/config:auto_segmenter_config",
        "//ift/freq",
        "//ift/freq:mock_probability_calculator",
        "@abseil-cpp//absl/flags:flag",
        "@abseil-cpp//absl/flags:reflection",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "glyph_closure_cache_test",
    size = "small",
    srcs = [
        "glyph_closure_cache_test.cc",
    ],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":common",
        ":encoder",
        ":segmentation_info",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:test_font_loader",
        "//ift/freq:common",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
        "@harfbuzz",
    ],
)

cc_test(
    name = "condition_to_glyphs_index_test",
    size = "small",
    srcs = ["condition_to_glyphs_index_test.cc"],
    deps = [
        ":activation_condition",
        ":common",
        ":segmentation_context",
        "//ift/common",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/container:flat_hash_set",
        "@abseil-cpp//absl/container:node_hash_map",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "glyph_groupings_test",
    srcs = ["glyph_groupings_test.cc"],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":activation_condition",
        ":common",
        ":segmentation_context",
        ":segmentation_info",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:test_font_loader",
        "//ift/freq:common",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/container:node_hash_map",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "candidate_merge_test",
    size = "small",
    srcs = [
        "candidate_merge_test.cc",
        "mock_patch_size_cache.h",
    ],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":common",
        ":encoder",
        ":merge_strategy",
        ":segmentation_context",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:test_font_loader",
        "//ift/freq",
        "//ift/freq:common",
        "//ift/freq:mock_probability_calculator",
        "@abseil-cpp//absl/flags:flag",
        "@abseil-cpp//absl/flags:reflection",
        "@abseil-cpp//absl/log",
        "@abseil-cpp//absl/status",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "activation_condition_test",
    size = "small",
    srcs = [
        "activation_condition_test.cc",
    ],
    deps = [
        ":activation_condition",
        ":common",
        ":encoder",
        "//ift/common",
        "//ift/freq",
        "//ift/freq:common",
        "//ift/freq:mock_probability_calculator",
        "//ift/proto",
        "@abseil-cpp//absl/status",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "dependency_closure_test",
    size = "small",
    srcs = [
        "dependency_closure_test.cc",
    ],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":common",
        ":segmentation_context",
        ":segmentation_info",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:test_font_loader",
        "//ift/dep_graph",
        "//ift/freq:common",
        "@abseil-cpp//absl/status",
        "@bazel_tools//tools/cpp/runfiles",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "glyph_partition_test",
    srcs = ["glyph_partition_test.cc"],
    deps = [
        ":glyph_partition",
        "//ift/common",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/types:span",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "estimated_patch_size_cache_test",
    srcs = ["estimated_patch_size_cache_test.cc"],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":segmentation_context",
        "//ift/common",
        "//ift/common:test_font_loader",
        "@abseil-cpp//absl/status",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
        "@harfbuzz",
    ],
)

cc_test(
    name = "woff2_patch_size_cache_test",
    size = "small",
    srcs = ["woff2_patch_size_cache_test.cc"],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":common",
        ":segmentation_context",
        ":segmentation_info",
        "//ift/common",
        "//ift/common:test_font_loader",
        "@abseil-cpp//absl/status",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
        "@harfbuzz",
    ],
)

cc_test(
    name = "entry_graph_test",
    size = "small",
    srcs = [
        "entry_graph_test.cc",
    ],
    deps = [
        ":activation_condition",
        ":common",
        "//ift/common",
        "//ift/proto",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/container:flat_hash_set",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "entry_graph_equivalence_test",
    size = "small",
    srcs = [
        "entry_graph_equivalence_test.cc",
    ],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":activation_condition",
        ":common",
        "//ift/common",
        "//ift/config:segmentation_plan_cc_proto",
        "//ift/proto",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
        "@protobuf",
    ],
)

cc_test(
    name = "glyph_condition_set_test",
    size = "small",
    srcs = [
        "glyph_condition_set_test.cc",
    ],
    deps = [
        ":activation_condition",
        ":segmentation_context",
        "//ift/common",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)
