#include "ift/encoder/subsetter_settings.h"

#include "gtest/gtest.h"
#include "hb-ot.h"
#include "hb-subset.h"
#include "ift/common/font_data.h"
#include "ift/common/int_set.h"
#include "ift/common/test_font_loader.h"

using ift::common::hb_face_unique_ptr;
using ift::common::IntSet;
using ift::common::make_hb_face;

namespace ift::encoder {

class SubsetterSettingsTest : public ::testing::Test {
 protected:
  SubsetterSettingsTest() : roboto(make_hb_face(nullptr)) {
    auto loader = ift::common::TestFontLoader::Default().value();
    roboto = loader->LoadFace("ift/common/testdata/Roboto-Regular.ttf").value();
  }

  static IntSet NameIds(hb_face_t* face) {
    IntSet name_ids;
    unsigned count = 0;
    const hb_ot_name_entry_t* entries = hb_ot_name_list_names(face, &count);
    for (unsigned i = 0; i < count; i++) {
      name_ids.insert(entries[i].name_id);
    }
    return name_ids;
  }

  // Subsets roboto down to 'a' with settings applied and returns the name ids
  // found in the result.
  IntSet SubsetNameIds(const SubsetterSettings& settings) {
    hb_subset_input_t* input = hb_subset_input_create_or_fail();
    hb_set_add(hb_subset_input_unicode_set(input), 'a');
    settings.ConfigureInput(input);

    hb_face_unique_ptr subset =
        make_hb_face(hb_subset_or_fail(roboto.get(), input));
    hb_subset_input_destroy(input);
    return NameIds(subset.get());
  }

  hb_face_unique_ptr roboto;
};

TEST_F(SubsetterSettingsTest, DefaultRetainedNameIds) {
  ASSERT_EQ(SubsetterSettings::DefaultRetainedNameIds(),
            (IntSet{0, 1, 2, 3, 4, 5, 6}));
}

TEST_F(SubsetterSettingsTest, ConfigureInput_Unset) {
  // The input font has name ids beyond the default set, so this checks that
  // empty settings leave the subsetter's default in place.
  ASSERT_EQ(NameIds(roboto.get()),
            (IntSet{0, 1, 2, 3, 4, 5, 6, 7, 9, 11, 12, 13, 14}));

  SubsetterSettings settings;
  ASSERT_EQ(SubsetNameIds(settings),
            SubsetterSettings::DefaultRetainedNameIds());
}

TEST_F(SubsetterSettingsTest, ConfigureInput_RetainedNameIds) {
  SubsetterSettings settings;
  settings.retained_name_ids = {0, 1, 2, 3, 4, 5, 6, 13};
  ASSERT_EQ(SubsetNameIds(settings), (IntSet{0, 1, 2, 3, 4, 5, 6, 13}));
}

TEST_F(SubsetterSettingsTest, ConfigureInput_RetainedNameIdsReplaceDefault) {
  // The configured list replaces the default set rather than adding to it.
  // Name id 8 is not present in the input font.
  SubsetterSettings settings;
  settings.retained_name_ids = {1, 8, 13};
  ASSERT_EQ(SubsetNameIds(settings), (IntSet{1, 13}));
}

}  // namespace ift::encoder
