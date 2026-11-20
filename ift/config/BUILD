load("@protobuf//bazel:cc_proto_library.bzl", "cc_proto_library")
load("@protobuf//bazel:proto_library.bzl", "proto_library")
load("@rules_cc//cc:cc_library.bzl", "cc_library")
load("@rules_cc//cc:cc_test.bzl", "cc_test")

package(features = ["layering_check"])

proto_library(
    name = "segmentation_plan_proto",
    srcs = ["segmentation_plan.proto"],
    visibility = [
        "//visibility:public",
    ],
    deps = [
        ":common_proto",
    ],
)

cc_proto_library(
    name = "segmentation_plan_cc_proto",
    visibility = [
        "//visibility:public",
    ],
    deps = [
        ":segmentation_plan_proto",
    ],
)

proto_library(
    name = "common_proto",
    srcs = ["common.proto"],
    visibility = [
        "//visibility:public",
    ],
)

cc_proto_library(
    name = "common_cc_proto",
    visibility = ["//visibility:public"],
    deps = [":common_proto"],
)

proto_library(
    name = "segmenter_config_proto",
    srcs = ["segmenter_config.proto"],
    visibility = [
        "//visibility:public",
    ],
    deps = [
        ":common_proto",
        ":segmentation_plan_proto",
    ],
)

cc_proto_library(
    name = "segmenter_config_cc_proto",
    visibility = [
        "//visibility:public",
    ],
    deps = [
        ":segmenter_config_proto",
    ],
)

cc_library(
    name = "config_compiler",
    srcs = [
        "config_compiler.cc",
    ],
    hdrs = [
        "config_compiler.h",
    ],
    visibility = [
        "//visibility:public",
    ],
    deps = [
        ":load_codepoints",
        ":segmentation_plan_cc_proto",
        "//ift/common",
        "//ift/common:try",
        "//ift/encoder",
        "//ift/encoder:activation_condition",
        "//ift/encoder:common",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/strings",
        "@harfbuzz",
    ],
)

cc_library(
    name = "auto_segmenter_config",
    srcs = [
        "auto_segmenter_config.cc",
    ],
    hdrs = [
        "auto_segmenter_config.h",
    ],
    visibility = [
        "//visibility:public",
    ],
    deps = [
        ":load_codepoints",
        ":segmentation_plan_cc_proto",
        ":segmenter_config_cc_proto",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:try",
        "//ift/encoder:activation_condition",
        "//ift/encoder:common",
        "//ift/encoder:glyph_partition",
        "//ift/encoder:segmentation_context",
        "//ift/encoder:segmentation_info",
        "//ift/feature_registry",
        "//ift/freq",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/container:flat_hash_set",
        "@abseil-cpp//absl/log",
        "@abseil-cpp//absl/status",
        "@abseil-cpp//absl/status:statusor",
        "@abseil-cpp//absl/strings",
        "@harfbuzz",
    ],
)

cc_library(
    name = "load_codepoints",
    srcs = [
        "load_codepoints.cc",
    ],
    hdrs = [
        "load_codepoints.h",
    ],
    visibility = [
        "//visibility:public",
    ],
    deps = [
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:try",
        "//ift/freq",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/container:flat_hash_map",
        "@abseil-cpp//absl/status:statusor",
        "@abseil-cpp//absl/strings",
        "@harfbuzz",
        "@ift_encoder_data//:codepoint_count_cc_proto",
        "@ift_encoder_data//:metadata_cc_proto",
        "@riegeli//riegeli/bytes:fd_reader",
        "@riegeli//riegeli/records:record_reader",
    ],
)

cc_library(
    name = "segmenter_config_util",
    srcs = [
        "segmenter_config_util.cc",
    ],
    hdrs = [
        "segmenter_config_util.h",
    ],
    visibility = [
        "//visibility:public",
    ],
    deps = [
        ":load_codepoints",
        ":segmentation_plan_cc_proto",
        ":segmenter_config_cc_proto",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:try",
        "//ift/encoder",
        "//ift/encoder:activation_condition",
        "//ift/encoder:common",
        "//ift/encoder:merge_strategy",
        "//ift/feature_registry",
        "//ift/freq",
        "@abseil-cpp//absl/container:btree",
        "@abseil-cpp//absl/status:statusor",
        "@abseil-cpp//absl/strings",
        "@harfbuzz",
    ],
)

cc_test(
    name = "config_compiler_test",
    size = "small",
    srcs = [
        "config_compiler_test.cc",
    ],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":config_compiler",
        ":segmentation_plan_cc_proto",
        "//ift/common",
        "//ift/common:test_font_loader",
        "//ift/encoder",
        "@abseil-cpp//absl/status",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "auto_segmenter_config_test",
    size = "small",
    srcs = [
        "auto_segmenter_config_test.cc",
    ],
    data = [
        "//ift/common:testdata",
    ],
    deps = [
        ":auto_segmenter_config",
        ":load_codepoints",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:test_font_loader",
        "@abseil-cpp//absl/strings",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
        "@harfbuzz",
        "@protobuf",
    ],
)

cc_test(
    name = "load_codepoints_test",
    size = "small",
    srcs = [
        "load_codepoints_test.cc",
    ],
    data = [
        "//util:testdata",
    ],
    deps = [
        ":load_codepoints",
        "//ift/common:data_file_resolver",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)

cc_test(
    name = "segmenter_config_util_test",
    size = "small",
    srcs = [
        "segmenter_config_util_test.cc",
    ],
    data = [
        "//ift/common:testdata",
        "//util:testdata",
    ],
    deps = [
        ":segmenter_config_util",
        "//ift/common",
        "//ift/common:data_file_resolver",
        "//ift/common:test_font_loader",
        "//ift/encoder:common",
        "//ift/encoder:merge_strategy",
        "//ift/freq",
        "@abseil-cpp//absl/container:btree",
        "@googletest//:gtest",
        "@googletest//:gtest_main",
    ],
)
