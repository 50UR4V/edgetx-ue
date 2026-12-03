/*
 * Copyright (C) EdgeTX
 *
 * Based on code named
 *   opentx - https://github.com/opentx/opentx
 *   th9x - http://code.google.com/p/th9x
 *   er9x - http://code.google.com/p/er9x
 *   gruvin9x - http://code.google.com/p/gruvin9x
 *
 * License GPLv2: http://www.gnu.org/licenses/gpl-2.0.html
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#pragma once

enum class ChecksumResult {Success, Failed, None};

struct YamlParserCalls;

constexpr uint8_t MODELIDX_STRLEN = sizeof(MODEL_FILENAME_PREFIX "00");

const char * loadRadioSettingsYaml(bool checks);
const char * writeModelYaml(const char* filename);
// How the last readModelYaml() went, beyond its return value. The reader stops
// for good at the first list entry past a list's limit (the rest of the file
// is not read), and a text with nothing in it that the reader knows reads as
// an empty model: both still return "no error", as they always did, and a
// load from the card goes on with what was read. A caller that must not put
// such a file in place of a good model (a remote editor's save) looks here.
struct ModelReadInfo {
  bool stoppedEarly;  // the reader gave up before the end of the file
  bool nothingRead;   // no value of the file was stored
};
extern ModelReadInfo g_modelReadInfo;

// Returned (the very pointer) by readModelYaml() for a model that needs more
// model memory than the radio has; what was read of it must not be used
extern const char _modelTooLargeError[];
const char * readModelYaml(const char * filename, uint8_t * buffer, uint32_t size, const char* pathName = MODELS_PATH);
const char * patchModelYamlLabels(const char* filename, const char* newLabels, const char* pathName = MODELS_PATH);
bool YamlFileChecksum(const YamlNode* root_node, uint8_t* data, uint16_t* checksum);

void getModelNumberStr(uint8_t idx, char* model_idx);

const char* readYamlFile(const char* fullpath,
                         const YamlParserCalls* calls, void* parser_ctx,
                         ChecksumResult* checksum_result);
