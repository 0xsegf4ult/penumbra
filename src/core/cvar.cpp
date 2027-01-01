#include <penumbra/cvar.h>
#include <penumbra/base.h>

#include <stdlib.h>

namespace penumbra
{

static cvar_t* cvarlist = nullptr;

static bool parse_cstr(String str, char* buffer, usize capacity)
{
	if(str.len == 0 || str.len >= capacity)
		return false;

	memcpy(buffer, str.data, str.len);
	buffer[str.len] = '\0';
	return true;
}

void cvar_register(cvar_t* cvar)
{
	cvar->next = nullptr;

	switch(cvar->type)
	{
	case CVAR_TYPE_INT:
		cvar->int_v = cvar->int_defv;
		break;
	case CVAR_TYPE_FLOAT:
		cvar->float_v = cvar->float_defv;
		break;
	};

	if(cvar_get(cvar->name))
		return;

	if(!cvarlist || cvar->name < cvarlist->name)
	{
		cvar->next = cvarlist;
		cvarlist = cvar;
	}
	else
	{
		cvar_t* prev = cvarlist;
		cvar_t* cur = cvarlist->next;
		while(cur && cvar->name > cur->name)
		{
			prev = cur;
			cur = cur->next;
		}

		cvar->next = prev->next;
		prev->next = cvar;
	}
}

cvar_t* cvar_get(String name)
{
	cvar_t* cur = cvarlist;
	while(cur)
	{
		if(cur->name == name)
			return cur;

		cur = cur->next;
	}

	return nullptr;
}

void cvar_set(cvar_t* cvar, u64 value)
{
	switch(cvar->type)
	{
	case CVAR_TYPE_INT:
		cvar->int_v = static_cast<s32>(value);
		break;
	case CVAR_TYPE_FLOAT:
		memcpy(&cvar->float_v, &value, sizeof(f32));
		break;
	case CVAR_TYPE_STRING:
		break;
	}

	if(cvar->callback)
		cvar->callback(cvar);
}

void cvar_set_string(cvar_t* cvar, String str)
{
	switch(cvar->type)
	{
	case CVAR_TYPE_INT:
	{
		char buffer[64];
		if(parse_cstr(str, buffer, sizeof(buffer)))
		{
			char* end = nullptr;
			const long parsed = strtol(buffer, &end, 10);
			if(end != buffer)
				cvar->int_v = static_cast<s32>(parsed);
			else if(str == "true" || str == "TRUE" || str == "True")
				cvar->int_v = 1;
			else if(str == "false" || str == "FALSE" || str == "False")
				cvar->int_v = 0;
		}

		break;
	}
	case CVAR_TYPE_FLOAT:
	{
		char buffer[64];
		if(parse_cstr(str, buffer, sizeof(buffer)))
		{
			char* end = nullptr;
			const f32 parsed = strtof(buffer, &end);
			if(end != buffer)
				cvar->float_v = parsed;
		}

		break;
	}
	case CVAR_TYPE_STRING:
		break;
	}

	if(cvar->callback)
		cvar->callback(cvar);
}

}
