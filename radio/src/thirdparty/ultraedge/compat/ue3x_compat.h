// UltraEdge 3.x port shim. Force-included ahead of thirdparty/ultraedge/companion_emit.cpp (radio/src/CMakeLists.txt)
// for the overlay, which is written against EdgeTX 2.12.
// It maps 2.12 names that EdgeTX main renamed or merged. Remove an entry when the overlay itself moves on.
// Since the model arena (upstream #7199) the overlay is no longer byte-identical to the live repo: its edits are
// tagged `ue3x-arena` and lean on ue3x_model_access.h (arena accessors, 2.12 wire numbering). See PORT-NOTES.md.
#pragma once
#include "ue3x_model_access.h"
#if defined(__cplusplus) && defined(STORAGE_MODELSLIST)
#include "edgetx.h"
#include "storage/modelslist.h"

// 2.12: `modelslist` (cells) + `modelslabels` (labels). main: one `modelCellManager`, label calls on the cell.
static ModelsList& modelslist = modelCellManager;
struct Ue3xModelsLabelsCompat {
  ModelsVector getAllModels() { return modelCellManager.getAllModels(); }
  void updateModelCell(ModelCell* c) { c->updateModelCell(); }
  LabelsVector getLabelsByModel(ModelCell* c) { return c->getLabels(); }
  bool addLabelToModel(const std::string& l, ModelCell* c) { return modelCellManager.addLabelToModel(l, c); }
};
static Ue3xModelsLabelsCompat modelslabels;
#endif
