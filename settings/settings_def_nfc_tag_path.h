/* Single-source definitions: NFC tag path setting.
 * Grammar identical to settings_def_audio_dsp_path.h; row order is menu
 * display order; h2json.py parses these rows for the Crowdin source
 * upload. */

/* The tag on the reader, not a setting kept: no configuration.c row. */
#ifndef SETTINGS_DEF_CONFIG_PASS
S_PATH_DS(path_nfc_tag, NFC_TAG,
      "nfc_tag",
      directory_nfc_tag, SD_FLAG_NONE, CMD_EVENT_NFC_TAG, "bin|sky|dump|mfd", NULL, 0,
      "NFC Tag",
      "The tag file on the core's NFC reader. Start takes the tag off.")
#endif
S_BOOL(nfc_hardware_reader, NFC_HARDWARE_READER,
      "nfc_hardware_reader",
      DEFAULT_NFC_HARDWARE_READER, SD_FLAG_NONE, 0, CMD_EVENT_NFC_HARDWARE,
      "NFC Hardware Reader",
      "Read and write the tag on the NFC reader of this device while no tag file is placed.")
