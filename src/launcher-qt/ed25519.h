// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include <QByteArray>

// Verifies an Ed25519 signature (RFC 8032): publicKey is 32 bytes, signature 64. The launcher checks the patch
// manifest with it, so it carries its own small implementation instead of needing OpenSSL on every platform
bool ed25519Verify(const QByteArray& message, const QByteArray& signature, const QByteArray& publicKey);
