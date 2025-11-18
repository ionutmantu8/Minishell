// SPDX-License-Identifier: BSD-3-Clause

#include <stdio.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include "cmd.h"
#include "utils.h"

#define READ 0
#define WRITE 1

/**
 * Internal change-directory command.
 */
static bool shell_cd(word_t *dir)
{
	if (!dir)
		return false;
	if (chdir(dir->string) == 0)
		return true;
	chdir(dir->string);
	return false;
}

/**
 * Internal exit/quit command.
 */
static int shell_exit(void)
{
	return SHELL_EXIT;
}

/**
 * Helper function for handling redirections in child processes.
 */
/**
 * Check and handle input redirection.
 */
static bool check_in(simple_command_t *s)
{
	if (s->in) {
		char *input = get_word(s->in);

		int fd_in = open(input, O_RDONLY);

		if (fd_in < 0)
			return false;
		dup2(fd_in, 0);
		close(fd_in);
	}
	return true;
}

/**
 * Check and handle output redirection.
 */
/**
 * Utility function to open a file with the appropriate flags.
 */
static int open_file_with_flags(const char *filename, int flags, mode_t mode, bool append)
{
	if (append)
		return open(filename, flags | O_APPEND, mode);
	else
		return open(filename, flags | O_TRUNC, mode);
}

static bool check_out(simple_command_t *s)
{
	if (s->out) {
		char *output = get_word(s->out);
		int aux = open_file_with_flags(output, O_WRONLY | O_CREAT, 0644, s->io_flags == IO_OUT_APPEND);

		if (aux < 0) {
			free(output);
			return false;
		}
		dup2(aux, STDOUT_FILENO);
		close(aux);
		free(output);
	}
	return true;
}

static bool check_err(simple_command_t *s)
{
	if (s->err) {
		char *error = get_word(s->err);
		int aux = open_file_with_flags(error, O_WRONLY | O_CREAT, 0644, s->io_flags == IO_ERR_APPEND);

		if (aux < 0) {
			free(error);
			return false;
		}
		dup2(aux, STDERR_FILENO);
		close(aux);
		free(error);
	}
	return true;
}

/**
 * Helper function for handling redirections in child processes.
 */
static bool handle_redirections(simple_command_t *s)
{
	return check_in(s) && check_out(s) && check_err(s);
}

/**
 * Execute an external command.
 */
static int execute_external(simple_command_t *s)
{
	pid_t pid = fork();

	if (pid < 0)
		return -1;
	if (pid == 0) {
		// Child process
		if (!handle_redirections(s))
			exit(127);
		int argc;
		char **argv = get_argv(s, &argc);

		execvp(argv[0], argv);

		for (int i = 0; i < argc; i++)
			free(argv[i]);
		free(argv);
		exit(127);
	}

	// Parent process
	int status;

	waitpid(pid, &status, 0);
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/**
 * Parse a simple command (internal, environment variable assignment,
 * external command).
 */
static int check_empty(simple_command_t *s)
{
	if (!s || !s->verb)
		return -1;
	return 0;
}
static int parse_simple(simple_command_t *s, int level, command_t *father)
{
	if (check_empty(s) == -1)
		return 0;
	char *cmd = get_word(s->verb);

	if (strcmp(cmd, "cd") == 0) {
		int aux = shell_cd(s->params);

		if (aux)
			return 0;
		else
			return 1;
	}

	if (strcmp(cmd, "exit") == 0 || strcmp(cmd, "quit") == 0) {
		free(cmd);
		return shell_exit();
	}

	if (strchr(cmd, '=')) {
		char *context = NULL;
		char *key = strtok_r(cmd, "=", &context);
		char *value = strtok_r(NULL, "=", &context);

		if (key && value) {
			if (setenv(key, value, 1) < 0) {
				free(cmd);
				return 1;
			}
		}
		free(cmd);
		return 0;
	}

	int result = execute_external(s);

	free(cmd);
	return result;
}

/**
 * Run two commands in parallel.
 */
static bool run_in_parallel(command_t *cmd1, command_t *cmd2, int level, command_t *father)
{
	pid_t pids[2];

	for (int i = 0; i < 2; i++) {
		pids[i] = fork();
		if (pids[i] < 0)
			return false;
		if (pids[i] == 0)
			exit(parse_command(i == 0 ? cmd1 : cmd2, level + 1, father));
	}

	int statuses[2];

	waitpid(pids[0], &statuses[0], 0);
	waitpid(pids[1], &statuses[1], 0);

	return WIFEXITED(statuses[0]) && WEXITSTATUS(statuses[0]) == 0 &&
		   WIFEXITED(statuses[1]) && WEXITSTATUS(statuses[1]) == 0;
}

/**
 * Run two commands connected by a pipe (cmd1 | cmd2).
 */
static int check_piping(int pipefd[2])
{
	if (pipe(pipefd) < 0)
		return -1;
	return 0;
}
static bool run_on_pipe(command_t *cmd1, command_t *cmd2, int level, command_t *father)
{
	int pipefd[2];
	int aux = check_piping(pipefd);

	if (aux < 0)
		return false;
	int status1, status2;
	pid_t pid1 = fork();
	pid_t pid2;

	if (pid1 == 0) {
		// First command: write to pipe

		close(pipefd[READ]);
		dup2(pipefd[WRITE], 1);
		close(pipefd[WRITE]);
		int aux = parse_command(cmd1, level, father);

		exit(aux);
	} else if (pid1 < 0) {
		return false;
	}
		pid2 = fork();
		if (pid2 < 0)
			return false;
		if (pid2 == 0) {
			// Second command: read from pipe
			dup2(pipefd[READ], STDIN_FILENO);
			close(pipefd[WRITE]);
			close(pipefd[READ]);
			exit(parse_command(cmd2, level + 1, father));
		} else {
			// Parent process
			close(pipefd[READ]);
			close(pipefd[WRITE]);
			waitpid(pid1, &status1, 0);
			waitpid(pid2, &status2, 0);
		}
	if (WIFEXITED(status1) && WEXITSTATUS(status1) == 0 &&
		WIFEXITED(status2) && WEXITSTATUS(status2) == 0) {
		return true;
	} else {
		return false;
	}
}

/**
 * Parse and execute a command.
 */
int parse_command(command_t *c, int level, command_t *father)
{
	if (!c)
		return 0;
	int aux;

	if (c->op == OP_NONE) {
		aux = parse_simple(c->scmd, level, father);
		return aux;
	}
	switch (c->op) {
	case OP_PARALLEL:
		if (run_in_parallel(c->cmd1, c->cmd2, level, c) == 0)
			return 0;
		else
			return 1;
	case OP_CONDITIONAL_NZERO:
		aux = parse_command(c->cmd1, level + 1, c);
		if (aux != 0) {
			aux = parse_command(c->cmd2, level + 1, c);
			return aux;
		}
		return 0;

	case OP_CONDITIONAL_ZERO:
		aux = parse_command(c->cmd1, level + 1, c);
		if (aux == 0) {
			aux = parse_command(c->cmd2, level + 1, c);
			return aux;
		}
		return 0;

	case OP_PIPE:
		if (run_on_pipe(c->cmd1, c->cmd2, level, c))
			aux = 0;
		else
			aux = 1;
		return aux;

	case OP_SEQUENTIAL:
		parse_command(c->cmd1, level + 1, c);
		return parse_command(c->cmd2, level + 1, c);

	default:
		return SHELL_EXIT;
	}
}
