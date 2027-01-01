/* Wine-native contract test. This process never executes a PE image. */
#include "virtual.c"

#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "FAIL at line %d: %s\n", __LINE__, #condition); return 1; } } while (0)
static int check_native64(void)
{
    MEMORY_BASIC_INFORMATION info;
    umeshu_guest_layout_v1 out;
    union apc_call call = {0};
    union apc_result result = {0};
    size_t done = 0;
    uint32_t value = 0;
    void *k = (void *)UMESHU_GUEST_SHARED_ADDRESS;
    void *rw;
    FILE *fp;
    int fd;

    virtual_init();
    virtual_alloc_first_thread_data();
    CHECK( guest_relocated && (UINT_PTR)user_shared_data >= UMESHU_GUEST_WINDOW_SIZE );
    CHECK( __wine_umeshu_guest_layout( &out, sizeof(out), UMESHU_GUEST_ABI_VERSION ) == STATUS_DEVICE_NOT_READY );
    fp = tmpfile();
    CHECK( fp );
    fd = fileno( fp );
    CHECK( !ftruncate( fd, host_page_size ) );
    rw = mmap( NULL, host_page_size, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0 );
    CHECK( rw != MAP_FAILED );
    CHECK( !map_shared_page( user_shared_data, fd ) );
    main_image_info.Machine = IMAGE_FILE_MACHINE_AMD64;
    publish_guest_layout();
    CHECK( __wine_umeshu_guest_layout( &out, sizeof(out), 42 ) == STATUS_REVISION_MISMATCH );
    CHECK( __wine_umeshu_guest_layout( &out, 8, UMESHU_GUEST_ABI_VERSION ) == STATUS_INFO_LENGTH_MISMATCH );
    CHECK( !__wine_umeshu_guest_layout( &out, sizeof(out), UMESHU_GUEST_ABI_VERSION ) );
    CHECK( !umeshu_guest_validate( &out ) && out.guest_bits == 64 );
    CHECK( out.shared_data == (UINT_PTR)__wine_umeshu_user_shared_data() );
    CHECK( in_private_shared_view( (char *)user_shared_data + host_page_size ) );
    CHECK( get_host_page_vprot( (char *)user_shared_data + host_page_size ) == 0 );
    CHECK( get_host_page_vprot( (char *)user_shared_data + 0x10000 ) == 0 );
    CHECK( in_private_shared_view( (char *)user_shared_data + 0x1ffff ) );
    CHECK( !in_private_shared_view( (char *)user_shared_data + 0x20000 ) );
    CHECK( !virtual_uninterrupted_read_memory( (char *)user_shared_data + host_page_size, &value, 1 ) );
    CHECK( out.host_page_size == sysconf(_SC_PAGESIZE) );
    CHECK( !NtQueryVirtualMemory( NtCurrentProcess(), k, MemoryBasicInformation, &info, sizeof(info), NULL ) );
    CHECK( info.BaseAddress == k && info.AllocationBase == k && info.RegionSize == page_size );
    CHECK( info.State == MEM_COMMIT && info.Protect == PAGE_READONLY );
    CHECK( !NtQueryVirtualMemory( NtCurrentProcess(), user_shared_data, MemoryBasicInformation, &info, sizeof(info), NULL ) );
    CHECK( info.State != MEM_COMMIT );
    *(uint32_t *)rw = 0x12345678;
    CHECK( !NtReadVirtualMemory( NtCurrentProcess(), k, &value, 4, &done ) && done == 4 && value == 0x12345678 );
    *(uint32_t *)rw = 0x87654321;
    CHECK( !NtReadVirtualMemory( NtCurrentProcess(), k, &value, 4, &done ) && done == 4 && value == 0x87654321 );
    CHECK( NtReadVirtualMemory( NtCurrentProcess(), (char *)k + 4095, &value, 4, &done ) == STATUS_PARTIAL_COPY && done == 1 );
    CHECK( NtReadVirtualMemory( NtCurrentProcess(), (char *)k + 4096, &value, 4, &done ) == STATUS_PARTIAL_COPY && !done );
    CHECK( NtReadVirtualMemory( NtCurrentProcess(), user_shared_data, &value, 4, &done ) == STATUS_PARTIAL_COPY && done == 0 );
    call.type = APC_GUEST_READ;
    call.guest_memory.generation = out.generation;
    call.guest_memory.addr = UMESHU_GUEST_SHARED_ADDRESS;
    call.guest_memory.size = 4;
    CHECK( !guest_memory_apc( &call, &result, FALSE ) && !memcmp( result.guest_memory.data, rw, 4 ) );
    call.type = APC_GUEST_WRITE;
    CHECK( guest_memory_apc( &call, &result, FALSE ) == STATUS_PARTIAL_COPY );
    call.type = APC_GUEST_READ;
    call.guest_memory.addr = UMESHU_GUEST_SHARED_ADDRESS + page_size;
    CHECK( guest_memory_apc( &call, &result, FALSE ) == STATUS_PARTIAL_COPY );
    call.guest_memory.addr = out.shared_data;
    CHECK( guest_memory_apc( &call, &result, FALSE ) == STATUS_PARTIAL_COPY );
    call.guest_memory.addr = UMESHU_GUEST_SHARED_ADDRESS;
    call.guest_memory.generation++;
    CHECK( guest_memory_apc( &call, &result, FALSE ) == STATUS_PROCESS_IS_TERMINATING );
    CHECK( !munmap( rw, host_page_size ) );
    fclose( fp );
    printf( "PASS virtual.c native x64 contract, host pages %lu, PE not executed\n", (unsigned long)host_page_size );
    return 0;
}

/* Exercise only native address arithmetic and view management here. On a
 * 16 KiB host this does not permit execution of a 4 KiB-page Windows app. */
static int check_window( BOOL laa )
{
    struct file_view *alias = NULL, *module = NULL;
    struct pe_image_info image = {0};
    struct thread_data *thread;
    union apc_call call = {0};
    union apc_result reply = {0};
    IMAGE_DOS_HEADER *dos;
    IMAGE_NT_HEADERS32 *nt;
    TEB32 *wow;
    ULONG old;
    FILE *fp;
    SIZE_T size;
    void *rw, *ptr;
    int fd;

    virtual_init();
    thread = virtual_alloc_first_thread_data();
    CHECK( guest_window_requested && guest_relocated );
    CHECK( !reserve_guest_window() );
    CHECK( guest_window_base && !(guest_window_base & (limit_4g - 1)) );
    CHECK( !reserve_shared_alias( &alias ) );
    CHECK( alias->base == guest_wow_pointer( UMESHU_GUEST_SHARED_ADDRESS ) );
    fp = tmpfile();
    CHECK( fp );
    fd = fileno( fp );
    CHECK( !ftruncate( fd, host_page_size ) );
    rw = mmap( NULL, host_page_size, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0 );
    CHECK( rw != MAP_FAILED );
    CHECK( !map_shared_page( user_shared_data, fd ) );
    CHECK( !map_shared_page( alias->base, fd ) );
    *(uint32_t *)rw = 0x11223344;
    CHECK( *(volatile uint32_t *)alias->base == 0x11223344 );
    *(uint32_t *)rw = 0xaabbccdd;
    CHECK( *(volatile uint32_t *)user_shared_data == 0xaabbccdd );
    CHECK( *(volatile uint32_t *)alias->base == 0xaabbccdd );

    /* An image lacking relocation records must map at its preferred guest
     * address. The native displacement alone cannot justify relocation. */
    image.machine = IMAGE_FILE_MACHINE_I386;
    image.base = 0x400000;
    image.image_charact = IMAGE_FILE_RELOCS_STRIPPED;
    CHECK( !map_image_view( &module, &image, 0x10000, 0, 0x7fff0000, 0 ) );
    CHECK( module->base == (void *)(guest_window_base + image.base) );
    dos = module->base;
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = sizeof(*dos);
    nt = (IMAGE_NT_HEADERS32 *)(dos + 1);
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = image.machine;
    nt->FileHeader.Characteristics = image.image_charact;
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    nt->OptionalHeader.SizeOfImage = 0x10000;
    nt->OptionalHeader.ImageBase = image.base;
    CHECK( !virtual_relocate_module( module->base ) );
    nt->OptionalHeader.ImageBase -= 0x10000;
    CHECK( virtual_relocate_module( module->base ) == STATUS_CONFLICTING_ADDRESSES );
    main_image_info.Machine = image.machine;
    main_image_info.ImageCharacteristics = laa ? IMAGE_FILE_LARGE_ADDRESS_AWARE : 0;
    main_module = module->base;
    set_large_address_space();
    publish_guest_layout();
    CHECK( guest_layout.guest_bits == 32 && guest_layout.guest32_mode == UMESHU_GUEST_WINDOW );
    CHECK( guest_layout.guest_end == (laa ? limit_4g : limit_2g) );
    CHECK( guest_wow_address( main_module ) == image.base );
    CHECK( !guest_wow_pointer( 0 ) && !guest_wow_address( NULL ) );
    CHECK( guest_target_pointer( NULL, FALSE, FALSE ) == (void *)guest_window_base );
    CHECK( !guest_target_pointer( NULL, FALSE, TRUE ) );
    CHECK( guest_target_hidden( main_module ) && guest_target_hidden( user_shared_data ) );

    ptr = NULL;
    size = 0x10000;
    CHECK( !NtAllocateVirtualMemory( NtCurrentProcess(), &ptr, limit_2g - 1, &size,
                                     MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE ) );
    CHECK( in_guest_window( ptr ) && guest_wow_address( ptr ) < limit_2g );
    peb = (PEB *)((char *)ptr + 0xc000);
    wow_peb = (PEB32 *)((char *)peb + page_size);
    init_teb( thread, ptr );
    wow = get_wow_teb( thread->teb );
    CHECK( thread->teb->Tib.Self == &thread->teb->Tib );
    CHECK( guest_wow_pointer( wow->Tib.Self ) == wow );
    CHECK( guest_wow_pointer( wow->Peb ) == wow_peb );
    CHECK( (char *)wow + wow->WowTebOffset == (char *)thread->teb );

    call.type = APC_GUEST_READ;
    call.guest_memory.generation = guest_memory_generation();
    call.guest_memory.addr = UMESHU_GUEST_SHARED_ADDRESS;
    call.guest_memory.size = 4;
    CHECK( !guest_memory_apc( &call, &reply, FALSE ) && !memcmp( reply.guest_memory.data, rw, 4 ) );
    call.guest_memory.addr = (UINT_PTR)alias->base;
    CHECK( guest_memory_apc( &call, &reply, FALSE ) == STATUS_PARTIAL_COPY );
    call.guest_memory.addr = (UINT_PTR)ptr + 0x9000;
    CHECK( guest_memory_apc( &call, &reply, FALSE ) == STATUS_PARTIAL_COPY );
    CHECK( !guest_memory_apc( &call, &reply, TRUE ) );
    call.guest_memory.addr -= guest_window_base;
    call.type = APC_GUEST_WRITE;
    memcpy( call.guest_memory.data, rw, 4 );
    CHECK( !guest_memory_apc( &call, &reply, FALSE ) && !memcmp( (char *)ptr + 0x9000, rw, 4 ) );
    call.guest_memory.generation++;
    CHECK( guest_memory_apc( &call, &reply, FALSE ) == STATUS_PROCESS_IS_TERMINATING );

    ptr = alias->base;
    size = page_size;
    CHECK( NtProtectVirtualMemory( NtCurrentProcess(), &ptr, &size, PAGE_READWRITE, &old )
           == STATUS_INVALID_PAGE_PROTECTION );
    size = 0;
    CHECK( NtFreeVirtualMemory( NtCurrentProcess(), &ptr, &size, MEM_RELEASE ) == STATUS_INVALID_PARAMETER );
    CHECK( !munmap( rw, host_page_size ) );
    fclose( fp );
    printf( "PASS native simulated WoW64 views, LAA %d, host pages %lu, PE not executed\n",
            laa, (unsigned long)host_page_size );
    return 0;
}

int main( int argc, char **argv )
{
    if (argc != 2) return 2;
    if (!strcmp( argv[1], "native64" )) return check_native64();
    if (!strcmp( argv[1], "window" )) return check_window( FALSE );
    if (!strcmp( argv[1], "window-laa" )) return check_window( TRUE );
    if (!strcmp( argv[1], "page-policy" ))
    {
        virtual_init();
        configure_guest();
        CHECK( host_page_size > page_size );
        prepare_guest_window( IMAGE_FILE_MACHINE_I386 );
        return 2; /* should have terminated with guest_page_protection */
    }
    return 2;
}
