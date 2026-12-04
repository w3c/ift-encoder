#include "ift/encoder/subsetter_settings.h"

#include "hb-subset.h"
#include "ift/common/int_set.h"

using ift::common::IntSet;

namespace ift::encoder {

void SubsetterSettings::ConfigureInput(hb_subset_input_t* input) const {
  if (retained_name_ids.empty()) {
    return;
  }

  hb_set_t* name_ids = hb_subset_input_set(input, HB_SUBSET_SETS_NAME_ID);
  hb_set_clear(name_ids);
  retained_name_ids.union_into(name_ids);
}

IntSet SubsetterSettings::DefaultRetainedNameIds() {
  hb_subset_input_t* input = hb_subset_input_create_or_fail();
  if (!input) {
    return IntSet{};
  }

  IntSet name_ids(hb_subset_input_set(input, HB_SUBSET_SETS_NAME_ID));
  hb_subset_input_destroy(input);
  return name_ids;
}

}  // namespace ift::encoder
