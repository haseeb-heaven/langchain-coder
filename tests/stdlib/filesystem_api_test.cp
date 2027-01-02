/* Filesystem API regression test: File, Directory, Path, PathList,
 * DirectoryIterator and FileMetadata (stdlib/file.hp, stdlib/filesystem.hp).
 *
 * Covers existing and missing directories, empty directories, nested
 * creation, listing, file/directory distinction, path joining, parents,
 * extensions, absolute and relative paths, invalid paths, permission errors,
 * binary data with embedded NUL bytes, symlink copy/delete behaviour and
 * error propagation through the shared `error` type.
 */
#include <stdio.h>
#include "stdlib/filesystem.hp"

#if defined(__APPLE__)
#define CPLUS_TEST_ROOT "/private/tmp/cplus_fs_full_test"
#else
#define CPLUS_TEST_ROOT CPLUS_TEST_ROOT ""
#endif

static int failures = 0;
static int checks = 0;
static void check(int cond, const char *name) {
    checks++;
    if (!cond) {
        failures++;
        println("FAIL {}", name);
    } else {
        if (failures > 0) {
            /* failures are printed below; individual ok lines stay quiet */
        }
    }
}

int main(void) {
    Error err = Error();
    const char *root = CPLUS_TEST_ROOT "";
    Directory base = Directory(root);
    /* clean up from previous runs */
    if (base.exists()) {
        base.remove_all(&err);
    }
    check(!base.exists(), "base-missing");
    check(base.create(&err) == STDLIB_OK, "base-create");
    check(base.exists(), "base-exists");
    int empty = base.is_empty(&err);
    check(empty == 1, "base-empty");

    /* nested creation */
    Directory nested = Directory(CPLUS_TEST_ROOT "/a/b/c");
    check(nested.create_all(&err) == STDLIB_OK, "nested-create-all");
    check(nested.exists(), "nested-exists");
    check(nested.create_all(&err) == STDLIB_OK, "nested-create-all-again");
    Path nestedParent = nested.parent();
    check(strcmp(nestedParent.c_str(), CPLUS_TEST_ROOT "/a/b") == 0, "nested-parent");

    /* directory listing and types */
    File alpha = File(CPLUS_TEST_ROOT "/a/file.txt");
    check(alpha.create(&err) == STDLIB_OK, "file-create");
    check(alpha.write("hello\nworld\n", &err) == STDLIB_OK, "file-write");
    check(alpha.flush(&err) == STDLIB_OK, "file-flush");
    check(alpha.close(&err) == STDLIB_OK, "file-close");
    Directory aDir = Directory(CPLUS_TEST_ROOT "/a");
    PathList files = aDir.list_files(&err);
    Path fileEntry = files.at(0);
    string fileEntryName = fileEntry.filename();
    check(files.size() == 1 && strcmp(fileEntryName.c_str(), "file.txt") == 0, "list-files");
    PathList dirs = aDir.list_directories(&err);
    Path dirEntry = dirs.at(0);
    string dirEntryName = dirEntry.filename();
    check(dirs.size() == 1 && strcmp(dirEntryName.c_str(), "b") == 0, "list-dirs");
    PathList allEntries = aDir.list(&err);
    check(allEntries.size() == 2, "list-all");

    /* iterator */
    DirectoryIterator it = aDir.iterator(&err);
    check(it.valid(), "iter-valid");
    int seenFiles = 0;
    int seenDirs = 0;
    while (it.valid()) {
        if (it.is_file()) seenFiles++;
        if (it.is_directory()) seenDirs++;
        string entryPath = it.path();
        check(entryPath.len() > 0, "iter-path");
        int more = it.next(&err);
        if (more <= 0) break;
    }
    check(seenFiles == 1 && seenDirs == 1, "iter-types");
    it.drop();

    /* File read/write/append/readline/read_all */
    File f = File(CPLUS_TEST_ROOT "/a/file.txt");
    string line1 = f.read_line(&err);
    check(strcmp(line1.c_str(), "hello") == 0, "read-line-1");
    string line2 = f.read_line(&err);
    check(strcmp(line2.c_str(), "world") == 0, "read-line-2");
    f.close(&err);
    check(f.append("tail", &err) == STDLIB_OK, "file-append");
    f.close(&err);
    string allText = f.read_all(&err);
    check(strcmp(allText.c_str(), "hello\nworld\ntail") == 0, "read-all");

    /* binary preservation with NUL */
    File bin = File(CPLUS_TEST_ROOT "/a/bin.dat");
    check(bin.create(&err) == STDLIB_OK, "bin-create");
    char raw[5];
    raw[0] = 'A'; raw[1] = '\0'; raw[2] = 'B'; raw[3] = '\0'; raw[4] = 'C';
    check(bin.write_bytes(raw, 5, &err) == STDLIB_OK, "bin-write");
    string binContent = bin.read_all(&err);
    check(binContent.len() == 5, "bin-len");
    check(binContent.at(0) == 'A' && binContent.at(1) == '\0' && binContent.at(2) == 'B' && binContent.at(3) == '\0' && binContent.at(4) == 'C', "bin-bytes");
    bin.close(&err);

    /* copy / rename / truncate / replace */
    File copied = File(CPLUS_TEST_ROOT "/a/bin_copy.dat");
    check(bin.copy_to(copied.c_str(), &err) == STDLIB_OK, "file-copy-to");
    check(copied.exists(), "file-copied-exists");
    check(copied.size(&err) == 5, "file-copied-size");
    File renamed = File(CPLUS_TEST_ROOT "/a/bin_copy.dat");
    check(renamed.rename_to(CPLUS_TEST_ROOT "/a/bin_renamed.dat", &err) == STDLIB_OK, "file-rename-to");
    check(renamed.exists(), "file-renamed-exists");
    check(!copied.exists(), "file-old-gone");
    check(renamed.truncate(3, &err) == STDLIB_OK, "file-truncate");
    check(renamed.size(&err) == 3, "file-truncated-size");
    check(renamed.replace("replaced", &err) == STDLIB_OK, "file-replace");
    string replaced = renamed.read_all(&err);
    check(strcmp(replaced.c_str(), "replaced") == 0, "file-replaced-content");
    check(renamed.remove(&err) == STDLIB_OK, "file-remove");
    check(!renamed.exists(), "file-removed-gone");

    /* directory copy_to and remove_all */
    Directory sourceDir = Directory(CPLUS_TEST_ROOT "/a");
    check(sourceDir.copy_to(CPLUS_TEST_ROOT "/a_copy", &err) == STDLIB_OK, "dir-copy-to");
    Directory copiedDir = Directory(CPLUS_TEST_ROOT "/a_copy");
    check(copiedDir.exists(), "dir-copy-exists");
    Directory copiedSubdir = Directory(CPLUS_TEST_ROOT "/a_copy/b/c");
    check(copiedSubdir.exists(), "dir-copy-nested");
    check(copiedDir.remove_all(&err) == STDLIB_OK, "dir-copy-remove-all");
    check(!copiedDir.exists(), "dir-copy-removed");

    /* errors: missing file, invalid paths */
    File missing = File(CPLUS_TEST_ROOT "/no_such_file.txt");
    check(!missing.exists(), "missing-not-exists");
    string missingRead = missing.read_all(&err);
    check(!err.ok() && missingRead.len() == 0, "missing-read-error");
    Path invalid = Path("");
    check(!invalid.exists(), "empty-path-not-exists");
    Path absoluteEmpty = invalid.absolute(&err);
    check(!err.ok(), "empty-path-absolute-error");
    File createNew = File(CPLUS_TEST_ROOT "/a/file.txt");
    check(createNew.create_new(&err) == STDLIB_FAIL, "create-new-existing-fails");
    check(err.failed_now(), "create-new-error-set");

    /* Path operations */
    Path doc = Path("documents/report.tar.gz");
    string baseName = doc.filename();
    string stemName = doc.stem();
    string extName = doc.extension();
    Path docParent = doc.parent();
    check(strcmp(baseName.c_str(), "report.tar.gz") == 0, "path-filename");
    check(strcmp(stemName.c_str(), "report.tar") == 0, "path-stem");
    check(strcmp(extName.c_str(), ".gz") == 0, "path-extension");
    check(strcmp(docParent.c_str(), "documents") == 0, "path-parent");
    Path docs = Path("documents");
    Path joinedPath = docs.join("report.txt");
    string joinedText = joinedPath.to_string();
    check(strcmp(joinedText.c_str(), "documents/report.txt") == 0, "path-join");
    Path absJoin = docs.join("/etc/passwd");
    string absJoinText = absJoin.to_string();
    check(strcmp(absJoinText.c_str(), "/etc/passwd") == 0, "path-join-absolute");
    Path messy = Path("a/./b/../c//d");
    Path clean = messy.normalize();
    string cleanText = clean.to_string();
    check(strcmp(cleanText.c_str(), "a/c/d") == 0, "path-normalize");
    Path up = Path("/a/../../b");
    Path upNorm = up.normalize();
    string upText = upNorm.to_string();
    check(strcmp(upText.c_str(), "/b") == 0, "path-normalize-root");
    Path absoluteRel = Path("x/y");
    Path absPath = absoluteRel.absolute(&err);
    check(absPath.is_absolute(), "path-absolute");
    check(err.ok(), "path-absolute-ok");
    Path underTmp = Path("/tmp/foo/bar.txt");
    Path relPath = underTmp.relative_to("/tmp", &err);
    check(err.ok(), "path-relative-ok");
    string relText = relPath.to_string();
    check(strcmp(relText.c_str(), "foo/bar.txt") == 0, "path-relative-value");
    Path notUnder = Path("/etc/passwd");
    Path failRel = notUnder.relative_to(CPLUS_TEST_ROOT "", &err);
    check(!err.ok(), "path-relative-not-under");
    Path rel = Path("a/b");
    check(rel.is_relative() && !rel.is_absolute(), "path-relative-flags");

    /* metadata */
    Directory metadataDir = Directory(CPLUS_TEST_ROOT "/a");
    FileMetadata meta = FileMetadata(metadataDir.c_str());
    check(meta.exists() && meta.is_directory() && !meta.is_file(), "metadata-dir");
    FileMetadata metaFile = FileMetadata(CPLUS_TEST_ROOT "/a/file.txt");
    check(metaFile.exists() && metaFile.is_file() && metaFile.size() > 0, "metadata-file");
    check(metaFile.is_readable() && metaFile.is_writable(), "metadata-perms");
    FileMetadata metaMissing = FileMetadata(CPLUS_TEST_ROOT "/nope");
    check(!metaMissing.exists(), "metadata-missing");

    /* root removal refused */
    Directory rootDir = Directory("/");
    check(rootDir.remove_all(&err) == STDLIB_FAIL, "remove-root-refused");
    check(err.failed_now(), "remove-root-error");


    /* symlink behaviour: copy preserves link, remove_all unlinks link only */
    Directory symRoot = Directory(CPLUS_TEST_ROOT "/symroot");
    check(symRoot.create_all(&err) == STDLIB_OK, "symroot-create");
    File realFile = File(CPLUS_TEST_ROOT "/symroot/real.txt");
    realFile.create(&err);
    realFile.write("target-data", &err);
    realFile.close(&err);
    check(symlink("real.txt", CPLUS_TEST_ROOT "/symroot/link.txt") == 0, "symlink-create");
    FileMetadata linkMeta = FileMetadata(CPLUS_TEST_ROOT "/symroot/link.txt");
    check(linkMeta.exists() && linkMeta.is_symbolic_link() && linkMeta.is_file(), "symlink-metadata");
    check(symRoot.copy_to(CPLUS_TEST_ROOT "/symcopy", &err) == STDLIB_OK, "symroot-copy");
    FileMetadata copiedLinkMeta = FileMetadata(CPLUS_TEST_ROOT "/symcopy/link.txt");
    check(copiedLinkMeta.is_symbolic_link(), "symlink-copied-as-link");
    File copiedLink = File(CPLUS_TEST_ROOT "/symcopy/link.txt");
    string linkTarget = copiedLink.read_all(&err);
    check(strcmp(linkTarget.c_str(), "target-data") == 0, "symlink-copied-content");

    Directory outside = Directory(CPLUS_TEST_ROOT "/outside");
    check(outside.create_all(&err) == STDLIB_OK, "outside-create");
    File keepFile = File(CPLUS_TEST_ROOT "/outside/keep.txt");
    keepFile.create(&err);
    keepFile.write("keep", &err);
    keepFile.close(&err);
    Directory linkDir = Directory(CPLUS_TEST_ROOT "/link_dir");
    check(symlink(CPLUS_TEST_ROOT "/outside", CPLUS_TEST_ROOT "/link_dir") == 0, "symlink-dir-create");
    Directory dirlink = Directory(CPLUS_TEST_ROOT "/link_dir");
    check(dirlink.remove_all(&err) == STDLIB_OK, "symlink-dir-remove-all");
    FileMetadata removedLinkMeta = FileMetadata(CPLUS_TEST_ROOT "/link_dir");
    check(removedLinkMeta.exists() == 0, "symlink-dir-removed");
    FileMetadata keptMeta = FileMetadata(CPLUS_TEST_ROOT "/outside/keep.txt");
    check(keptMeta.exists() == 1, "symlink-target-kept");

    /* permission error */
    Directory readonlyDir = Directory(CPLUS_TEST_ROOT "/readonly");
    check(readonlyDir.create_all(&err) == STDLIB_OK, "readonly-create");
    check(chmod(CPLUS_TEST_ROOT "/readonly", 0555) == 0, "readonly-chmod");
    File denied = File(CPLUS_TEST_ROOT "/readonly/denied.txt");
    check(denied.create(&err) == STDLIB_FAIL, "permission-create-fails");
    check(err.failed_now(), "permission-error-set");
    check(chmod(CPLUS_TEST_ROOT "/readonly", 0755) == 0, "readonly-restore");
    check(readonlyDir.remove(&err) == STDLIB_OK, "empty-dir-remove");

    /* regression #1036: copying onto the same file through another spelling
     * must be refused and must leave the source intact */
    Directory aliasDir = Directory(CPLUS_TEST_ROOT "/copy_alias");
    check(aliasDir.create_all(&err) == STDLIB_OK, "alias-dir-create");
    File aliasSource = File(CPLUS_TEST_ROOT "/copy_alias/source.txt");
    check(aliasSource.create(&err) == STDLIB_OK, "alias-source-create");
    check(aliasSource.write("important payload 1234567890", &err) == STDLIB_OK, "alias-source-write");
    check(aliasSource.flush(&err) == STDLIB_OK, "alias-source-flush");
    aliasSource.close(&err);
    check(aliasSource.copy_to(CPLUS_TEST_ROOT "/copy_alias/./source.txt", &err) == STDLIB_FAIL,
          "copy-dot-alias-refused");
    check(err.failed_now(), "copy-dot-alias-error");
    string aliasBody = aliasSource.read_all(&err);
    check(strcmp(aliasBody.c_str(), "important payload 1234567890") == 0,
          "copy-dot-alias-source-intact");
    check(link(CPLUS_TEST_ROOT "/copy_alias/source.txt",
               CPLUS_TEST_ROOT "/copy_alias/hard.txt") == 0, "alias-hardlink-create");
    check(aliasSource.copy_to(CPLUS_TEST_ROOT "/copy_alias/hard.txt", &err) == STDLIB_FAIL,
          "copy-hardlink-refused");
    check(err.failed_now(), "copy-hardlink-error");
    string hardBody = aliasSource.read_all(&err);
    check(strcmp(hardBody.c_str(), "important payload 1234567890") == 0,
          "copy-hardlink-source-intact");
    check(symlink("source.txt", CPLUS_TEST_ROOT "/copy_alias/link.txt") == 0,
          "alias-symlink-create");
    check(aliasSource.copy_to(CPLUS_TEST_ROOT "/copy_alias/link.txt", &err) == STDLIB_FAIL,
          "copy-symlink-refused");
    check(err.failed_now(), "copy-symlink-error");
    string symBody = aliasSource.read_all(&err);
    check(strcmp(symBody.c_str(), "important payload 1234567890") == 0,
          "copy-symlink-source-intact");
    FileMetadata aliasLinkMeta = FileMetadata(CPLUS_TEST_ROOT "/copy_alias/link.txt");
    check(aliasLinkMeta.is_symbolic_link(), "copy-symlink-still-link");

    /* regression #1037: a failed copy must not delete a destination it never
     * opened or created */
    Directory destDir = Directory(CPLUS_TEST_ROOT "/copy_dest");
    check(destDir.create_all(&err) == STDLIB_OK, "dest-dir-create");
    File readonlyDest = File(CPLUS_TEST_ROOT "/copy_dest/readonly.txt");
    check(readonlyDest.create(&err) == STDLIB_OK, "dest-readonly-create");
    check(readonlyDest.write("precious existing file", &err) == STDLIB_OK, "dest-readonly-write");
    check(readonlyDest.flush(&err) == STDLIB_OK, "dest-readonly-flush");
    readonlyDest.close(&err);
    check(chmod(CPLUS_TEST_ROOT "/copy_dest/readonly.txt", 0444) == 0, "dest-readonly-chmod");
    check(aliasSource.copy_to(CPLUS_TEST_ROOT "/copy_dest/readonly.txt", &err) == STDLIB_FAIL,
          "copy-readonly-dest-fails");
    check(err.failed_now(), "copy-readonly-dest-error");
    FileMetadata readonlyDestMeta = FileMetadata(CPLUS_TEST_ROOT "/copy_dest/readonly.txt");
    check(readonlyDestMeta.exists(), "copy-readonly-dest-kept");
    check(chmod(CPLUS_TEST_ROOT "/copy_dest/readonly.txt", 0644) == 0, "dest-readonly-restore");
    File readonlyKept = File(CPLUS_TEST_ROOT "/copy_dest/readonly.txt");
    string readonlyKeptBody = readonlyKept.read_all(&err);
    check(strcmp(readonlyKeptBody.c_str(), "precious existing file") == 0,
          "copy-readonly-dest-content-kept");
    Directory emptyDest = Directory(CPLUS_TEST_ROOT "/copy_dest/empty");
    check(emptyDest.create(&err) == STDLIB_OK, "dest-empty-dir-create");
    check(aliasSource.copy_to(CPLUS_TEST_ROOT "/copy_dest/empty", &err) == STDLIB_FAIL,
          "copy-onto-empty-dir-fails");
    check(emptyDest.exists(), "copy-onto-empty-dir-kept");

    /* Directory::copy_to: a destination entry it could not open (an existing
     * empty directory, EISDIR) must survive the failed copy */
    Directory treeSource = Directory(CPLUS_TEST_ROOT "/copy_tree_src");
    check(treeSource.create_all(&err) == STDLIB_OK, "tree-source-create");
    File treeSourceFile = File(CPLUS_TEST_ROOT "/copy_tree_src/entry.txt");
    check(treeSourceFile.create(&err) == STDLIB_OK, "tree-source-file-create");
    check(treeSourceFile.write("tree data", &err) == STDLIB_OK, "tree-source-file-write");
    treeSourceFile.close(&err);
    Directory treeDest = Directory(CPLUS_TEST_ROOT "/copy_tree_dst");
    check(treeDest.create_all(&err) == STDLIB_OK, "tree-dest-create");
    Directory treeCollision = Directory(CPLUS_TEST_ROOT "/copy_tree_dst/entry.txt");
    check(treeCollision.create(&err) == STDLIB_OK, "tree-dest-collision-create");
    check(treeSource.copy_to(CPLUS_TEST_ROOT "/copy_tree_dst", &err) == STDLIB_FAIL,
          "tree-copy-collision-fails");
    check(treeCollision.exists(), "tree-dest-collision-kept");

    /* regression #1091: a directory source must be refused before the
     * pre-existing destination file is opened and truncated */
    File dirCopyVictim = File(CPLUS_TEST_ROOT "/copy_alias/dir_victim.txt");
    check(dirCopyVictim.create(&err) == STDLIB_OK, "dir-copy-victim-create");
    check(dirCopyVictim.write("PRECIOUS DATA", &err) == STDLIB_OK, "dir-copy-victim-write");
    check(dirCopyVictim.flush(&err) == STDLIB_OK, "dir-copy-victim-flush");
    dirCopyVictim.close(&err);
    File dirCopySource = File(CPLUS_TEST_ROOT "/copy_alias");
    check(dirCopySource.copy_to(CPLUS_TEST_ROOT "/copy_alias/dir_victim.txt", &err) ==
              STDLIB_FAIL,
          "dir-copy-source-refused");
    check(err.failed_now(), "dir-copy-source-error");
    File dirCopyKept = File(CPLUS_TEST_ROOT "/copy_alias/dir_victim.txt");
    check(dirCopyKept.size(&err) == 13, "dir-copy-victim-size-kept");
    string dirCopyBody = dirCopyKept.read_all(&err);
    check(strcmp(dirCopyBody.c_str(), "PRECIOUS DATA") == 0,
          "dir-copy-victim-content-kept");

    /* regression #1097: a destination that resolves inside the source through
     * a symlink must be refused before anything is created */
    Directory symlinkDestSource = Directory(CPLUS_TEST_ROOT "/copy_sym_src");
    check(symlinkDestSource.create_all(&err) == STDLIB_OK, "symdest-source-create");
    Directory symlinkDestSub = Directory(CPLUS_TEST_ROOT "/copy_sym_src/sub");
    check(symlinkDestSub.create(&err) == STDLIB_OK, "symdest-sub-create");
    File symlinkDestFile = File(CPLUS_TEST_ROOT "/copy_sym_src/sub/entry.txt");
    check(symlinkDestFile.create(&err) == STDLIB_OK, "symdest-file-create");
    check(symlinkDestFile.write("x", &err) == STDLIB_OK, "symdest-file-write");
    symlinkDestFile.close(&err);
    Directory symlinkDestOut = Directory(CPLUS_TEST_ROOT "/copy_sym_out");
    check(symlinkDestOut.create(&err) == STDLIB_OK, "symdest-out-create");
    check(symlink(CPLUS_TEST_ROOT "/copy_sym_src/sub",
                  CPLUS_TEST_ROOT "/copy_sym_out/link") == 0,
          "symdest-out-link");
    check(symlinkDestSource.copy_to(CPLUS_TEST_ROOT "/copy_sym_out/link", &err) ==
              STDLIB_FAIL,
          "symdest-copy-refused");
    check(err.failed_now(), "symdest-copy-error");
    check(filesystem_is_directory_path(CPLUS_TEST_ROOT "/copy_sym_src/sub/sub") == 0,
          "symdest-no-recursion");
    check(symlinkDestSource.copy_to(CPLUS_TEST_ROOT "/copy_sym_out/link/deep", &err) ==
              STDLIB_FAIL,
          "symdest-child-copy-refused");
    check(filesystem_is_directory_path(CPLUS_TEST_ROOT "/copy_sym_src/sub/deep") == 0,
          "symdest-child-no-creation");

    /* low-level file methods */
    File io = File(CPLUS_TEST_ROOT "/io.txt");
    check(io.create(&err) == STDLIB_OK, "io-create");
    check(io.write_line("alpha", &err) == STDLIB_OK, "io-write-line");
    check(io.write_all("beta", 4, &err) == STDLIB_OK, "io-write-all");
    long long pos = io.tell(&err);
    check(pos == 10, "io-tell");
    check(io.seek(0, SEEK_SET, &err) == STDLIB_OK, "io-seek");
    char small[4];
    int got = io.read(small, 3, &err);
    check(got == 3 && small[0] == 'a' && small[2] == 'p', "io-read");
    int got2 = io.read_bytes(small, 3, &err);
    check(got2 == 3 && small[0] == 'h', "io-read-bytes");
    io.close(&err);
    check(io.size(&err) == 10, "io-size");
    int emptyFlag = io.is_empty(&err);
    check(emptyFlag == 0, "io-not-empty");

    /* directory edge cases */
    Directory missingDir = Directory(CPLUS_TEST_ROOT "/does_not_exist");
    int emptyErr = missingDir.is_empty(&err);
    check(emptyErr == -1 && err.failed_now(), "missing-is-empty-error");
    Path rootPath = Path("/");
    Path rootParent = rootPath.parent();
    check(strcmp(rootParent.c_str(), "/") == 0, "root-parent");
    Path single = Path("file.txt");
    Path singleParent = single.parent();
    check(strcmp(singleParent.c_str(), "") == 0, "single-parent");
    Path hidden = Path(".profile");
    string hiddenExt = hidden.extension();
    check(strcmp(hiddenExt.c_str(), "") == 0, "hidden-no-ext");
    Path archive = Path("a.tar.gz");
    string archiveExt = archive.extension();
    check(strcmp(archiveExt.c_str(), ".gz") == 0, "double-ext");
    Path trailingJoin = Path("/tmp/");
    Path joinedTrailing = trailingJoin.join("x");
    string joinedTrailingText = joinedTrailing.to_string();
    check(strcmp(joinedTrailingText.c_str(), "/tmp/x") == 0, "join-trailing-slash");
    Path doubleSlash = Path("a//b");
    Path normalizedSlash = doubleSlash.normalize();
    string normalizedSlashText = normalizedSlash.to_string();
    check(strcmp(normalizedSlashText.c_str(), "a/b") == 0, "normalize-double-slash");

    /* symlink + ".." traversal guard: the validated, normalized path must be
     * the one operated on, and symlink components must never be followed. */
    Directory escapeRoot = Directory(CPLUS_TEST_ROOT "/escape");
    check(escapeRoot.create_all(&err) == STDLIB_OK, "escape-root-create");
    Directory sandbox = Directory(CPLUS_TEST_ROOT "/escape/sandbox");
    check(sandbox.create_all(&err) == STDLIB_OK, "escape-sandbox-create");
    Directory sub = Directory(CPLUS_TEST_ROOT "/escape/sandbox/sub");
    check(sub.create_all(&err) == STDLIB_OK, "escape-sub-create");
    Directory escapeOutside = Directory(CPLUS_TEST_ROOT "/escape/sandbox/outside");
    check(escapeOutside.create_all(&err) == STDLIB_OK, "escape-outside-create");
    Directory outsideNested =
        Directory(CPLUS_TEST_ROOT "/escape/sandbox/outside/nested");
    check(outsideNested.create_all(&err) == STDLIB_OK, "escape-nested-create");
    File escapeSentinel = File(CPLUS_TEST_ROOT "/escape/sandbox/outside/keep.txt");
    escapeSentinel.create(&err);
    escapeSentinel.write("keep", &err);
    escapeSentinel.close(&err);
    File escapeNestedSentinel =
        File(CPLUS_TEST_ROOT "/escape/sandbox/outside/nested/keep2.txt");
    escapeNestedSentinel.create(&err);
    escapeNestedSentinel.write("keep2", &err);
    escapeNestedSentinel.close(&err);
    check(symlink("outside", CPLUS_TEST_ROOT "/escape/sandbox/sub/link") == 0,
          "escape-link-create");
    Directory sneaky =
        Directory(CPLUS_TEST_ROOT "/escape/sandbox/sub/link/..");
    sneaky.remove_all(&err);
    FileMetadata escapeSentinelMeta =
        FileMetadata(CPLUS_TEST_ROOT "/escape/sandbox/outside/keep.txt");
    check(escapeSentinelMeta.exists(), "escape-outside-survives");
    check(symlink("outside",
                  CPLUS_TEST_ROOT "/escape/sandbox/link_to_outside") == 0,
          "escape-prefix-link-create");
    Directory throughLink =
        Directory(CPLUS_TEST_ROOT "/escape/sandbox/link_to_outside/nested");
    int throughRc = throughLink.remove_all(&err);
    check(throughRc == STDLIB_FAIL && err.failed_now(), "escape-symlink-prefix-refused");
    FileMetadata nestedMeta =
        FileMetadata(CPLUS_TEST_ROOT "/escape/sandbox/outside/nested/keep2.txt");
    check(nestedMeta.exists(), "escape-nested-target-survives");
    err.clear();
    Directory finalLink =
        Directory(CPLUS_TEST_ROOT "/escape/sandbox/link_to_outside");
    int finalLinkRc = finalLink.remove_all(&err);
    FileMetadata linkMetaAfter =
        FileMetadata(CPLUS_TEST_ROOT "/escape/sandbox/link_to_outside");
    check(finalLinkRc == STDLIB_OK && linkMetaAfter.exists() == 0,
          "escape-final-symlink-unlinked");
    check(nestedMeta.exists(), "escape-final-link-target-survives");
    Path absolutePath = Path("/tmp/foo");
    err.clear();
    Path absRelative = absolutePath.relative_to(".", &err);
    check(!err.ok(), "relative-dot-absolute-error");
    Path relativePath = Path("a/b");
    err.clear();
    Path relDot = relativePath.relative_to(".", &err);
    string relDotText = relDot.to_string();
    check(err.ok() && strcmp(relDotText.c_str(), "a/b") == 0,
          "relative-dot-relative-ok");

    Directory dotDirectory = Directory(".");
    check(dotDirectory.remove_all(&err) == STDLIB_FAIL, "remove-dot-refused");
    err.clear();
    Path dotPath = Path(".");
    Path dotNormalized = dotPath.normalize();
    string dotNormalizedText = dotNormalized.to_string();
    check(strcmp(dotNormalizedText.c_str(), ".") == 0, "normalize-dot");
    Path cancelledPath = Path("a/..");
    Path cancelledNormalized = cancelledPath.normalize();
    string cancelledText = cancelledNormalized.to_string();
    check(strcmp(cancelledText.c_str(), ".") == 0, "normalize-cancel");
    Path relativeBase = Path("a/b");
    Path relativeSelf = relativeBase.relative_to(".", &err);
    check(err.ok(), "relative-dot-ok");
    string relativeSelfText = relativeSelf.to_string();
    check(strcmp(relativeSelfText.c_str(), "a/b") == 0, "relative-dot");
    File freshFile = File(CPLUS_TEST_ROOT "/a/new_unique.txt");
    check(freshFile.create_new(&err) == STDLIB_OK, "create-new-fresh");
    freshFile.close(&err);
    freshFile.remove(&err);
    check(sourceDir.copy_to(CPLUS_TEST_ROOT "/a/inside", &err) == STDLIB_FAIL,
          "copy-inside-refused");
    err.clear();

    /* Low-level helper entry points: the static coverage scanner counts
     * every top-level inline function in the header, so exercise each helper
     * directly as well as through the public classes. */
    string helperNormalized = filesystem_normalize_string("a/./b/../c");
    check(strcmp(helperNormalized.c_str(), "a/c") == 0, "helper-normalize");
    check(filesystem_byte_at("abc", 1) == 'b', "helper-byte-at");
    string helperName = filesystem_filename_string("/x/y/z.txt");
    check(strcmp(helperName.c_str(), "z.txt") == 0, "helper-filename");
    check(filesystem_is_directory_path(CPLUS_TEST_ROOT "/a") == 1,
          "helper-is-directory");
    check(filesystem_is_file_path(CPLUS_TEST_ROOT "/a/file.txt") == 1,
          "helper-is-file");
    string helperStem = filesystem_stem_string("/x/y/archive.tar.gz");
    check(strcmp(helperStem.c_str(), "archive.tar") == 0, "helper-stem");
    string helperExt = filesystem_extension_string("/x/y/archive.tar.gz");
    check(strcmp(helperExt.c_str(), ".gz") == 0, "helper-extension");
    string helperParent = filesystem_parent_string("/x/y/z");
    check(strcmp(helperParent.c_str(), "/x/y") == 0, "helper-parent");

    PathList directList = PathList();
    check(directList.is_empty(), "pathlist-ctor-empty");
    check(directList.push_back("b") == 0, "pathlist-push-b");
    check(directList.push_back("a") == 0, "pathlist-push-a");
    directList.sort();
    Path firstSorted = directList.at(0);
    check(strcmp(firstSorted.c_str(), "a") == 0, "pathlist-sort");

    Error listErr = Error();
    PathList listed = filesystem_list_directory(CPLUS_TEST_ROOT "/a", &listErr);
    check(listErr.ok() && listed.size() > 0, "helper-list-directory");

    Error createAllErr = Error();
    check(filesystem_create_all(CPLUS_TEST_ROOT "/helpers/deep", &createAllErr) ==
              STDLIB_OK,
          "helper-create-all");
    Directory helperDir = Directory(CPLUS_TEST_ROOT "/helpers");
    check(helperDir.exists(), "helper-create-all-exists");
    Error removeTreeErr = Error();
    check(filesystem_remove_tree(CPLUS_TEST_ROOT "/helpers", &removeTreeErr) ==
              STDLIB_OK,
          "helper-remove-tree");
    check(!helperDir.exists(), "helper-remove-tree-gone");

    Error iteratorErr = Error();
    DirectoryIterator rawIterator =
        DirectoryIterator(CPLUS_TEST_ROOT "/a", &iteratorErr);
    check(rawIterator.valid(), "iterator-ctor-valid");
    rawIterator.drop();

    FileMetadata helperMeta = filesystem_metadata(CPLUS_TEST_ROOT "/a/file.txt");
    check(helperMeta.exists() && helperMeta.is_file(), "helper-metadata");

    check(base.remove_all(&err) == STDLIB_OK, "final-remove-all");
    check(!base.exists(), "final-gone");
    println("FILESYSTEM_API checks={} failures={}", checks, failures);
    return failures == 0 ? 0 : 1;
}
