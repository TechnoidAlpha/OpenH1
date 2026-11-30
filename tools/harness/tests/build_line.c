/* build_line.c: one bounded line for Settings. */
#include "harness.h"
#include "under_test.c"

static void clear_buffer(char *out, unsigned long size)
{
	unsigned long i;
	for (i = 0; i < size; i++)
		out[i] = 'X';
}

int main(int argc, char **argv)
{
	char const *case_name;
	char out[256];
	char small[80];

	case_name = argc > 1 ? argv[1] : "";
	CASE("os_windows_11") { CHECK(build_line_os("Windows", "Windows", "10.0.22000", out, sizeof(out)) && strcmp(out, "Windows 11 (10.0.22000)") == 0, "Windows 11 threshold"); CHECK(build_line_os("Windows", "WINDOWS", "10.0.26300", out, sizeof(out)) && strcmp(out, "Windows 11 (10.0.26300)") == 0, "Windows case"); return 0; }
	CASE("os_windows_other") { CHECK(build_line_os("Windows", "Windows", "10.0.19045", out, sizeof(out)) && strcmp(out, "Windows 10 (10.0.19045)") == 0, "Windows 10"); CHECK(build_line_os("Windows", "Windows", "6.1.7601", out, sizeof(out)) && strcmp(out, "Windows (6.1.7601)") == 0, "other Windows"); CHECK(build_line_os("Windows", "Windows", "junk", out, sizeof(out)) && strcmp(out, "Windows") == 0, "junk Windows"); return 0; }
	CASE("os_unix") { CHECK(build_line_os("macOS", "Darwin", "24.6.0", out, sizeof(out)) && strcmp(out, "macOS (Darwin 24.6.0)") == 0, "Darwin"); CHECK(build_line_os("Linux x86-64", "Linux", "6.8.0-49-generic #1 SMP", out, sizeof(out)) && strcmp(out, "Linux x86-64 (kernel 6.8.0-49-generic)") == 0, "Linux release"); CHECK(build_line_os("host", NULL, "release", out, sizeof(out)) && strcmp(out, "host (release)") == 0, "unknown system"); return 0; }
	CASE("os_defaults") { CHECK(build_line_os(NULL, "Linux", NULL, out, sizeof(out)) && strcmp(out, "unknown OS") == 0, "unknown platform"); CHECK(build_line_os("Linux", "Linux", "123456789012345678901234567890123456789", out, sizeof(out)) && strlen(out) == strlen("Linux (kernel 12345678901234567890123456789012)"), "release cap"); return 0; }
	CASE("os_size_zero") { clear_buffer(out, sizeof(out)); CHECK(!build_line_os("Linux", "Linux", "6", out, 0) && out[0] == 'X', "zero size writes nothing"); return 0; }
	CASE("about_all") { CHECK(build_line_about("build 42", "Linux", "RTX 4090", "Core i7", out, sizeof(out)) && strcmp(out, "GOAT H1 build 42 | Linux | GPU: RTX 4090 | CPU: Core i7") == 0, "all parts"); return 0; }
	CASE("about_empty") { CHECK(build_line_about(NULL, "Linux", "GPU", "CPU", out, sizeof(out)) && strcmp(out, "GOAT H1 | Linux | GPU: GPU | CPU: CPU") == 0, "empty build"); CHECK(build_line_about("B", "", "G", "C", out, sizeof(out)) && strcmp(out, "GOAT H1 B | GPU: G | CPU: C") == 0, "empty OS"); CHECK(build_line_about("B", "O", NULL, "C", out, sizeof(out)) && strcmp(out, "GOAT H1 B | O | CPU: C") == 0, "empty GPU"); CHECK(build_line_about("B", "O", "G", "", out, sizeof(out)) && strcmp(out, "GOAT H1 B | O | GPU: G") == 0, "empty CPU"); CHECK(build_line_about("", NULL, "", NULL, out, sizeof(out)) && strcmp(out, "GOAT H1") == 0, "all empty"); return 0; }
	CASE("about_clean") { CHECK(build_line_about("  B\t\n 42  ", "O|S", " G  card ", " C\r\nP ", out, sizeof(out)) && strcmp(out, "GOAT H1 B 42 | O/S | GPU: G card | CPU: C P") == 0, "cleaned parts"); CHECK(build_line_about("B", "  O", "G", "C", out, sizeof(out)) && strcmp(out, "GOAT H1 B | O | GPU: G | CPU: C") == 0, "no space after a separator"); return 0; }
	CASE("about_cut_order") { CHECK(!build_line_about("BUILD", "OPERATING SYSTEM", "GRAPHICS", "PROCESSOR", small, 33) && strcmp(small, "GOAT H1 BUILD | OPERATING SYSTEM") == 0, "CPU then GPU before characters"); return 0; }
	CASE("about_small") { CHECK(!build_line_about("B", "O", "G", "C", out, 1) && out[0] == '\0', "size one"); clear_buffer(out, sizeof(out)); CHECK(!build_line_about("B", "O", "G", "C", out, 0) && out[0] == 'X', "size zero"); return 0; }
	CASE("version_branches") { CHECK(build_line_version_os("B", "O", out, sizeof(out)) && strcmp(out, "It names this build, B, and O.") == 0, "both"); CHECK(build_line_version_os(NULL, "O", out, sizeof(out)) && strcmp(out, "It names this build and O.") == 0, "OS only"); CHECK(build_line_version_os("B", NULL, out, sizeof(out)) && strcmp(out, "It names this build, B.") == 0, "build only"); CHECK(build_line_version_os(NULL, NULL, out, sizeof(out)) && strcmp(out, "It names this build.") == 0, "neither"); CHECK(strchr(out, '\n') == NULL, "no trailing newline"); return 0; }
	CASE("version_clean") { CHECK(build_line_version_os(" B\t42 ", " O\nS ", out, sizeof(out)) && strcmp(out, "It names this build, B 42, and O S.") == 0, "cleaned help"); return 0; }
	CASE("version_small") { CHECK(!build_line_version_os("BUILD", "OS", small, 12) && small[11] == '\0', "small buffer"); return 0; }
	return 2;
}
