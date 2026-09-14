#pragma once

// A single journal serializes SD save transactions. Publish it only after the
// replacement is complete; retain the old image until the new name is durable.
// Call recover() after mounting SD and before resolving a saved image's path.
namespace GotekSave {
static const char* const journal = "/.gotek-save";

template<class FS> bool removeIfPresent(FS& fs, const String& path) {
  return !fs.exists(path) || fs.remove(path);
}

template<class FS> bool recover(FS& fs) {
  if (!fs.exists(journal)) return true;
  auto f = fs.open(journal, "r");
  if (!f || f.size() < 2 || f.size() > 512) return false;
  char path[513] = {};
  const size_t n = f.size();
  if (f.read(reinterpret_cast<uint8_t*>(path), n) != (int)n) return false;
  f.close();
  if (path[0] != '/' || strlen(path) != n) return false;
  String sav(path), backup = sav + ".gti-bak", tmp = sav + ".tmp";
  if (!fs.exists(sav)) {
    // Roll back an interrupted replacement, or finish creating the first save.
    String source = fs.exists(backup) ? backup : tmp;
    if (!fs.exists(source) || !fs.rename(source, sav)) return false;
  }
  if (!removeIfPresent(fs, backup) || !removeIfPresent(fs, tmp)) return false;
  return fs.remove(journal);
}

inline void ignoreError(const char*, uint32_t) {}

// fromMaster rebuilds the save from the master even when a save exists.
// onError(step, sector or byte offset, or UINT32_MAX when neither applies)
// reports the failing step while errno is still meaningful.
template<class FS, class SectorReader>
bool patch(FS& fs, const String& master, const String& sav,
           const uint8_t* map, uint32_t mapBits, SectorReader readSector,
           bool fromMaster = false,
           void (*onError)(const char*, uint32_t) = ignoreError) {
  auto fail = [&](const char* step, uint32_t n = UINT32_MAX) {
    onError(step, n);
    return false;
  };
  if (!recover(fs)) return fail("recover an earlier save");
  if (sav.length() < 2 || sav.length() > 512 || sav[0] != '/')
    return fail("save path");
  String tmp = sav + ".tmp", backup = sav + ".gti-bak";
  if (!removeIfPresent(fs, tmp) || fs.exists(backup))
    return fail("clear old .tmp/.gti-bak");
  auto in = fs.open(!fromMaster && fs.exists(sav) ? sav : master, "r");
  if (!in) return fail("open image to copy");
  const size_t size = in.size();
  if (!size) return fail("image size", size);
  auto out = fs.open(tmp, "w");
  if (!out) return fail("create .tmp");
  uint8_t buf[512];
  bool ok = true;
  // The last sector may be partial: a CPC .dsk is 256-byte headers plus tracks.
  auto length = [size](size_t offset) {
    return size - offset < 512 ? size - offset : (size_t)512;
  };
  for (size_t copied = 0; copied < size; copied += sizeof(buf)) {
    const size_t n = length(copied);
    if (in.read(buf, n) != (int)n || out.write(buf, n) != n) {
      ok = fail("copy short at byte", copied); break;
    }
  }
  in.close();
  out.flush();
  if (ok && out.size() != size) ok = fail("copy size", out.size());
  out.close();
  if (!ok) { fs.remove(tmp); return false; }
  out = fs.open(tmp, "r+");
  if (!out) { fail("reopen .tmp"); fs.remove(tmp); return false; }
  uint32_t packedIndex = 0;
  for (uint32_t i = 0; i < mapBits; ++i) {
    if (!(map[i >> 3] & (1u << (i & 7)))) continue;
    const size_t offset = (size_t)i * 512;
    if (offset >= size || !readSector(i, packedIndex++, buf) ||
        !out.seek(offset) || out.write(buf, length(offset)) != length(offset)) {
      ok = fail("write sector", i); break;
    }
  }
  out.flush();
  if (ok && out.size() != size) ok = fail("patched size", out.size());
  out.close();
  if (!ok) { fs.remove(tmp); return false; }

  String pending = String(journal) + ".tmp";
  if (!removeIfPresent(fs, pending)) return fail("clear old journal");
  out = fs.open(pending, "w");
  if (!out) return fail("create journal");
  ok = out.write(reinterpret_cast<const uint8_t*>(sav.c_str()), sav.length()) == sav.length();
  out.flush();
  ok = ok && out.size() == sav.length();
  out.close();
  if (!ok || !fs.rename(pending, journal)) return fail("write journal");
  if (fs.exists(sav) && !fs.rename(sav, backup))
    return fail("rename the old save to .gti-bak");
  if (!fs.rename(tmp, sav)) {
    fail("rename .tmp to the save file");
    if (fs.exists(backup)) fs.rename(backup, sav);
    return false;
  }
  // Once installed the new image is valid. Leave the journal if cleanup fails;
  // recovery will finish it before the next save or library scan.
  recover(fs);
  return true;
}
} // namespace GotekSave
