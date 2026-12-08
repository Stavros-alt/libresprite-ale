// Aseprite
// Copyright (C) 2001-2015  David Capello
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/transaction.h"

#include "app/cmd_transaction.h"
#include "app/context_access.h"
#include "app/document.h"
#include "app/document_undo.h"
#include "doc/sprite.h"

#include <map>

namespace app {

using namespace doc;

namespace {

// One open Transaction per undo history; later ones on the same history
// join instead of pushing a new step.
std::map<DocumentUndo*, Transaction*>& openTransactions() {
  static std::map<DocumentUndo*, Transaction*> open;
  return open;
}

} // namespace

Transaction::Transaction(Context* ctx, const std::string& label, Modification modification)
  : m_ctx(ctx)
  , m_cmds(NULL)
  , m_owner(true)
{
  m_undo = m_ctx->activeDocument()->undoHistory();
  auto& open = openTransactions();
  auto it = open.find(m_undo);
  if (it != open.end()) {
    // join the open transaction and share the command list; commit and
    // and rollback do nothing, the owner settles everything.
    m_cmds = it->second->m_cmds;
    m_owner = false;
    return;
  }
  m_cmds = new CmdTransaction(label,
    modification == Modification::ModifyDocument,
    m_undo->savedCounter());

  // Here we are executing an empty CmdTransaction, just to save the
  // SpritePosition. Sub-cmds are executed then one by one, in
  // Transaction::execute()
  m_cmds->execute(m_ctx);
  open[m_undo] = this;
}

Transaction::~Transaction()
{
  try {
    // If it isn't committed, we have to rollback all changes.
    if (m_cmds)
      rollback();
  }
  catch (...) {
    // Just avoid throwing an exception in the dtor (just in case
    // rollback() failed).

    // TODO logging error
  }
}

void Transaction::commit()
{
  ASSERT(m_cmds);

  if (!m_owner) {
    // joined: the owner commits the shared commands as one step.
    m_cmds = NULL;
    return;
  }
  m_cmds->commit();
  m_undo->add(m_cmds);
  m_cmds = NULL;
  openTransactions().erase(m_undo);
}

void Transaction::rollback()
{
  if (!m_owner) {
    // joined: no private commands to undo, the owner settles everything.
    m_cmds = NULL;
    return;
  }
  ASSERT(m_cmds);

  m_cmds->undo();

  delete m_cmds;
  m_cmds = NULL;
  openTransactions().erase(m_undo);
}

void Transaction::execute(Cmd* cmd)
{
  try {
    cmd->execute(m_ctx);
  }
  catch (...) {
    delete cmd;
    throw;
  }

  try {
    m_cmds->add(cmd);
  }
  catch (...) {
    cmd->undo();
    delete cmd;
    throw;
  }
}

} // namespace app
