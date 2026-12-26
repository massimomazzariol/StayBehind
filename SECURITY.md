# Security

StayBehind! runs a Windows service as SYSTEM and loads a DLL into desktop programs, so security problems matter here.

Please do not open a public issue for one. Use **Security → Report a vulnerability** on this repository: only the maintainer sees it.

Worth reporting, for example: a way for a normal user to make the service or the agent run something, to write in its folders, to send it commands that are not in the closed list, or to have it answer a UAC prompt.

Only the latest release gets fixes. How the parts are separated is in [ARCHITECTURE.md](ARCHITECTURE.md#security).
