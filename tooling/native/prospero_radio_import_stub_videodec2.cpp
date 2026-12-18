/*
 * ProsperoRadio - Link-only standard-ELF facade for the Videodec2 import.
 * Copyright (C) 2026 BlackBearReloaded
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The ten names are libSceVideodec2's exports (the Showcase backdrop's
 * hardware decode, owner 2026-12-17). Like the AudioDec facade beside it,
 * these empty bodies exist only during linking: the builder writes the real
 * import table from them and the sysmodule resolves the NIDs at run time.
 */

extern "C" void sceVideodec2QueryComputeMemoryInfo()
{
}
extern "C" void sceVideodec2AllocateComputeQueue()
{
}
extern "C" void sceVideodec2ReleaseComputeQueue()
{
}
extern "C" void sceVideodec2QueryDecoderMemoryInfo()
{
}
extern "C" void sceVideodec2CreateDecoder()
{
}
extern "C" void sceVideodec2DeleteDecoder()
{
}
extern "C" void sceVideodec2MapDirectMemory()
{
}
extern "C" void sceVideodec2Reset()
{
}
extern "C" void sceVideodec2Decode()
{
}
extern "C" void sceVideodec2Flush()
{
}