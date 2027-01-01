#include <penumbra/cmd.h>
#include <penumbra/cvar.h>
#include <penumbra/base.h>
#include <penumbra/log.h>
#include <penumbra/vfs.h>

namespace penumbra
{

static cmd_t* cmdlist = nullptr;

void cmd_register(cmd_t* cmd)
{
	cmd->next = nullptr;

	if(cvar_get(cmd->name))
		return;

	if(cmd_get(cmd->name))
		return;

	if(!cmdlist || cmd->name < cmdlist->name)
	{
		cmd->next = cmdlist;
		cmdlist = cmd;
	}
	else
	{
		cmd_t* prev = cmdlist;
		cmd_t* cur = cmdlist->next;
		while(cur && cmd->name > cur->name)
		{
			prev = cur;
			cur = cur->next;
		}

		cmd->next = prev->next;
		prev->next = cmd;
	}
}

cmd_t* cmd_get(String name)
{
	cmd_t* cur = cmdlist;
	while(cur)
	{
		if(cur->name == name)
			return cur;
		
		cur = cur->next;
	}

	return nullptr;
}

static s32 cmd_tokenize(String cmd_text, String* argv)
{
	s32 argc = 0;

	usize start = str_find_first_not_of(cmd_text, " ");
	while(start != STR_NPOS)
	{
		usize end = str_find_first_of(cmd_text, " ", start);
		if(argc == 16)
			return argc;

		argv[argc++] = str_substr(cmd_text, start, end - start);
		start = str_find_first_not_of(cmd_text, " ", end);
	}

	return argc;
}

void cmd_executestring(String cmd_text)
{
	if(cmd_text && cmd_text.back() == '\r')
		cmd_text.remove_suffix(1);

	String argv[16];
	int argc = cmd_tokenize(cmd_text, argv);
	if(argc == 0)
		return;

	cmd_t* cm = cmd_get(argv[0]);
	if(cm)
	{
		cm->callback({&argv[1], usize(argc > 1 ? argc - 1 : 0u)});
		return;
	}

	cvar_t* cv = cvar_get(argv[0]); 
	if(cv)
	{
		if(argc == 1)
		{
			switch(cv->type)
			{
			case CVAR_TYPE_INT:
				log_print(STR_PRI " is %d\n", STR_FMT(cv->name), cv->int_v);
				break;
			case CVAR_TYPE_FLOAT:
				log_print(STR_PRI " is %.3f\n", STR_FMT(cv->name), cv->float_v);
				break;
			case CVAR_TYPE_STRING:
				log_print(STR_PRI " is " STR_PRI " \n", STR_FMT(cv->name), STR_FMT(cv->string_v));
				break;
			}
		}
		else
		{
			cvar_set_string(cv, argv[1]);	
		}

		return;
	}

	log_print("Unknown command: " STR_PRI "\n", STR_FMT(cmd_text));
}

void cmd_executescript(String text)
{
	size_t pos = 0;
	while(pos <= text.len)
	{
		auto end = str_find_char(text, '\n', pos);
		if(end == STR_NPOS)
			end = text.len;

		auto line = str_substr(text, pos, end - pos);
		auto first = str_find_first_not_of(line, " \t");
		if(first == STR_NPOS || line[first] != '#')
			cmd_executestring(line);

		pos = end + 1;
	}
}

constexpr int exec_max_depth = 16;
static int exec_depth = 0;

static void exec_cmd_cb(cmd_args_t args)
{
	if(args.len < 1)
	{
		log_print_str("usage: exec <path>\n");
		return;
	}

	if(exec_depth >= exec_max_depth)
	{
		log_print("exec: recursion limit reached (%d)\n", exec_max_depth);
		return;
	}

	auto file = vfs_open(args[0]);
	if(!file.data)
	{
		log_print("exec: could not open " STR_PRI "\n", STR_FMT(args[0]));
		return;
	}

	exec_depth++;
	if(file.size)
		cmd_executescript({reinterpret_cast<const char*>(file.data), file.size});
	exec_depth--;
	vfs_close(file);
}

static cmd_t exec_cmd
{
	.name = "exec",
	.callback = exec_cmd_cb
};

void cmd_init()
{
	cmd_register(&exec_cmd);
}


}
