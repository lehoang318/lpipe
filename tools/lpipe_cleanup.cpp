// ==========================================================================
// lpipe_cleanup.cpp — Remove stale /dev/shm/lpipe_* segments
//
// This utility scans /dev/shm for files matching "lpipe_*" and removes
// them via shm_unlink. Use it to clean up after a crash that left stale
// shared-memory segments.
//
// Build:
//   g++ -std=c++17 -o lpipe_cleanup lpipe_cleanup.cpp -lrt
//
// Usage:
//   ./lpipe_cleanup              # list candidates only (dry-run)
//   ./lpipe_cleanup --force      # actually remove them
// ==========================================================================

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>

#include <dirent.h>
#include <unistd.h>
#include <sys/mman.h>

static constexpr const char* kShmDir   = "/dev/shm";
static constexpr const char* kPrefix   = "lpipe_";

static bool has_prefix(const char* name, const char* prefix) {
    return std::strncmp(name, prefix, std::strlen(prefix)) == 0;
}

int main(int argc, char** argv) {
    bool force = (argc > 1 && std::strcmp(argv[1], "--force") == 0);

    DIR* dir = opendir(kShmDir);
    if (!dir) {
        perror("opendir /dev/shm");
        return 1;
    }

    std::vector<std::string> candidates;

    struct dirent* entry;
    while ((entry = readdir(dir)) != nullptr) {
        if (has_prefix(entry->d_name, kPrefix)) {
            candidates.emplace_back(entry->d_name);
        }
    }
    closedir(dir);

    if (candidates.empty()) {
        printf("No stale lpipe segments found in %s.\n", kShmDir);
        return 0;
    }

    printf("Found %zu stale lpipe segment(s) in %s:\n",
           candidates.size(), kShmDir);
    for (const auto& name : candidates) {
        printf("  /dev/shm/%s\n", name.c_str());
    }

    if (!force) {
        printf("\nDry-run mode. Use --force to remove.\n");
        return 0;
    }

    printf("\nRemoving...\n");
    for (const auto& name : candidates) {
        // Build full shm name (with leading slash)
        std::string shm_name = "/" + name;
        if (shm_unlink(shm_name.c_str()) == 0) {
            printf("  Removed: /dev/shm/%s\n", name.c_str());
        } else {
            perror(("  Failed: " + name).c_str());
        }
    }

    printf("Done.\n");
    return 0;
}
