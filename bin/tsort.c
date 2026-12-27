#include <err.h>
#include <search.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct node {
    char *name;
    size_t *succ, nsucc, cap;
    size_t indeg;
    int done, on_path;
};

static struct node *nodes;
static size_t nnodes, ncap;
static void *index_root;

struct key {
    const char *name;
    size_t i;
};

static int by_name(const void *a, const void *b) {
    return strcmp(((const struct key *)a)->name, ((const struct key *)b)->name);
}

static size_t intern(const char *name) {
    // Look it up
    struct key k = {name, 0}, **found = tfind(&k, &index_root, by_name);
    if (found) {
        return (*found)->i;
    }

    // Add it, and to the index
    if (nnodes == ncap) {
        nodes = realloc(nodes, (ncap = ncap ? 2 * ncap : 64) * sizeof *nodes);
        if (!nodes) {
            err(1, NULL);
        }
    }
    nodes[nnodes] = (struct node){.name = strdup(name)};
    struct key *nk = malloc(sizeof *nk);
    if (!nk || !nodes[nnodes].name) {
        err(1, NULL);
    }
    *nk = (struct key){nodes[nnodes].name, nnodes};
    if (!tsearch(nk, &index_root, by_name)) {
        err(1, NULL);
    }
    return nnodes++;
}

static void edge(size_t a, size_t b) {
    if (a == b) {
        return; // "x x" only says x is there
    }
    struct node *n = &nodes[a];
    for (size_t i = 0; i < n->nsucc; i++) {
        if (n->succ[i] == b) {
            return;
        }
    }
    if (n->nsucc == n->cap) {
        n->succ = realloc(n->succ,
                          (n->cap = n->cap ? 2 * n->cap : 4) * sizeof *n->succ);
    }
    n->succ[n->nsucc++] = b;
    nodes[b].indeg++;
}

static size_t pred_left(size_t n) {
    for (size_t p = 0; p < nnodes; p++) {
        for (size_t i = 0; !nodes[p].done && i < nodes[p].nsucc; i++) {
            if (nodes[p].succ[i] == n) {
                return p;
            }
        }
    }
    return n;
}

int main(int argc, char **argv) {
    // Open the file
    if (argc > 2 || (argc == 2 && argv[1][0] == '-' && argv[1][1])) {
        fputs("usage: tsort [file]\n", stderr);
        return 1;
    }
    FILE *f = argc == 2 && strcmp(argv[1], "-") ? fopen(argv[1], "r") : stdin;
    if (!f) {
        err(1, "%s", argv[1]);
    }

    // Read the pairs: words two by two, wherever the lines break
    char *line = NULL;
    size_t cap = 0, first = 0;
    int have = 0; // first is read, its second is not
    while (getline(&line, &cap, f) > 0) {
        for (char *w = strtok(line, " \t\n"); w; w = strtok(NULL, " \t\n")) {
            size_t i = intern(w);
            if (have) {
                edge(first, i);
            } else {
                first = i;
            }
            have = !have;
        }
    }
    if (ferror(f)) {
        err(1, "read");
    }
    if (have) {
        errx(1, "odd number of items");
    }

    // Sort in Kahn's order
    size_t *queue = malloc((nnodes + 1) * sizeof *queue); // each is in it once
    size_t qh = 0, qt = 0;
    if (!queue) {
        err(1, NULL);
    }
    for (size_t i = 0; i < nnodes; i++) {
        if (!nodes[i].indeg) {
            queue[qt++] = i;
        }
    }
    int status = 0;
    for (size_t left = nnodes; left; left--) {
        // None is ready: what is left has a cycle
        if (qh == qt) {
            status = 1;
            size_t cur = 0;
            while (nodes[cur].done) {
                cur++;
            }

            // Go back along predecessors until one repeats: path[j..k-1] is the
            // cycle, backwards
            size_t *path = malloc(left * sizeof *path), k = 0;
            while (!nodes[cur].on_path) {
                path[k++] = cur;
                nodes[cur].on_path = k; // its place, from 1
                cur = pred_left(cur);
            }

            // Report it, the way the edges go
            size_t j = (size_t)nodes[cur].on_path - 1;
            warnx("cycle in data");
            warnx("%s", nodes[cur].name);
            for (size_t i = k - 1; i > j; i--) {
                warnx("%s", nodes[path[i]].name);
            }
            for (size_t i = 0; i < k; i++) {
                nodes[path[i]].on_path = 0;
            }
            free(path);

            // Break it there
            nodes[cur].indeg = 0;
            queue[qt++] = cur;
        }

        // Print the next one; those after it wait for one fewer
        size_t i = queue[qh++];
        nodes[i].done = 1;
        puts(nodes[i].name);
        for (size_t k = 0; k < nodes[i].nsucc; k++) {
            struct node *s = &nodes[nodes[i].succ[k]];
            if (s->indeg &&
                --s->indeg == 0) { // 0 already: a cycle was broken there
                queue[qt++] = nodes[i].succ[k];
            }
        }
    }
    return fflush(stdout) ? 1 : status;
}
