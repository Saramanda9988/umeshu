/* This valid DLL exports the required name but targets the opposite bitness. */
__declspec(dllexport) int missing_entry(void)
{
    return 0;
}
