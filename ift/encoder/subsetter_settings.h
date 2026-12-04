#ifndef IFT_ENCODER_SUBSETTER_SETTINGS_H_
#define IFT_ENCODER_SUBSETTER_SETTINGS_H_

#include "hb-subset.h"
#include "ift/common/int_set.h"

namespace ift::encoder {

/*
 * Settings for the font subsetter which apply equally to every font a compiler
 * cuts: the initial font and all of the fonts it can be extended to.
 *
 * In contrast a SubsetDefinition describes what differs between those fonts.
 */
struct SubsetterSettings {
  /*
   * The name ids of the name table records to retain. If empty the subsetter's
   * default set (see DefaultRetainedNameIds()) is retained.
   */
  ift::common::IntSet retained_name_ids;

  /*
   * Applies these settings to a subset input. Settings which are unset leave
   * the input's existing configuration untouched.
   */
  void ConfigureInput(hb_subset_input_t* input) const;

  /*
   * Returns the set of name ids the subsetter retains when retained_name_ids
   * is not configured.
   */
  static ift::common::IntSet DefaultRetainedNameIds();
};

}  // namespace ift::encoder

#endif  // IFT_ENCODER_SUBSETTER_SETTINGS_H_
