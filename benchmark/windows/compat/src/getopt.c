/* Minimal POSIX getopt for building the mimalloc-bench benchmarks on Windows */

#include <stdio.h>
#include <string.h>

char* optarg;
int optind = 1;
int opterr = 1;
int optopt;

static int optpos = 1;

int
getopt(int argc, char* const argv[], const char* optstring) {
	optarg = NULL;
	if (optind >= argc || !argv[optind] || argv[optind][0] != '-' || !argv[optind][1])
		return -1;
	if (!strcmp(argv[optind], "--")) {
		++optind;
		return -1;
	}
	int option = (unsigned char)argv[optind][optpos];
	const char* spec = strchr(optstring, option);
	if (!spec || option == ':') {
		optopt = option;
		if (opterr && optstring[0] != ':')
			fprintf(stderr, "%s: invalid option -- '%c'\n", argv[0], option);
		if (!argv[optind][++optpos]) {
			++optind;
			optpos = 1;
		}
		return '?';
	}
	if (spec[1] == ':') {
		if (argv[optind][optpos + 1]) {
			optarg = &argv[optind][optpos + 1];
		} else if (optind + 1 < argc) {
			optarg = argv[++optind];
		} else {
			optopt = option;
			++optind;
			optpos = 1;
			if (opterr && optstring[0] != ':')
				fprintf(stderr, "%s: option requires an argument -- '%c'\n", argv[0], option);
			return optstring[0] == ':' ? ':' : '?';
		}
		++optind;
		optpos = 1;
	} else if (!argv[optind][++optpos]) {
		++optind;
		optpos = 1;
	}
	return option;
}
