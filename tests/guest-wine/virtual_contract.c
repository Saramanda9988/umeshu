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
#if defined(UMESHU_GUEST_EXPERIMENTAL) && UMESHU_GUEST_EXPERIMENTAL
    if (host_page_size == 16384)
    {
        umeshu_guest_subpages_v1 pages, flat;
        BYTE *table;
        const size_t first = out.shared_data >> page_shift;
        const size_t boundary = (size_t)0x1000000000 >> page_shift;
        void *span = (void *)((boundary - 1) << page_shift);
        CHECK( !guest_page_fault_gate );
        CHECK( __wine_umeshu_guest_layout( (void *)&flat, sizeof(flat) - 1, UMESHU_GUEST_SUBPAGE64_FLAT_ABI )
               == STATUS_INFO_LENGTH_MISMATCH && !guest_page_fault_gate );
        /* Simulate an unavailable reservation before negotiating the ABI. */
        table = guest_flat_vprot;
        guest_flat_vprot = NULL;
        CHECK( __wine_umeshu_guest_layout( (void *)&flat, sizeof(flat), UMESHU_GUEST_SUBPAGE64_FLAT_ABI )
               == STATUS_NOT_SUPPORTED && !guest_page_fault_gate );
        guest_flat_vprot = table;
        CHECK( __wine_umeshu_guest_layout( (void *)&pages, sizeof(pages) - 1, UMESHU_GUEST_SUBPAGE64_ABI )
               == STATUS_INFO_LENGTH_MISMATCH && !guest_page_fault_gate );
        CHECK( !__wine_umeshu_guest_layout( (void *)&pages, sizeof(pages), UMESHU_GUEST_SUBPAGE64_ABI ) );
        CHECK( pages.instance_id == out.instance_id && pages.generation == out.generation );
        CHECK( pages.protections == (UINT_PTR)pages_vprot );
        CHECK( pages.fault_base == out.shared_data + host_page_size && guest_page_fault_gate == pages.fault_base );
        CHECK( !get_host_page_vprot( (void *)pages.fault_base ) );
        CHECK( !__wine_umeshu_guest_layout( (void *)&flat, sizeof(flat), UMESHU_GUEST_SUBPAGE64_FLAT_ABI ) );
        CHECK( flat.abi_version == UMESHU_GUEST_SUBPAGE64_FLAT_ABI && flat.struct_size == sizeof(flat) );
        CHECK( flat.generation == pages.generation && flat.instance_id == pages.instance_id );
        CHECK( flat.fault_base == pages.fault_base && flat.protections == (UINT_PTR)guest_flat_vprot );
        table = (BYTE *)(UINT_PTR)flat.protections;
        CHECK( table && !((UINT_PTR)table & (UMESHU_GUEST_WINDOW_SIZE - 1)) );
        CHECK( table[first] == (VPROT_READ | VPROT_COMMITTED) );
        CHECK( !table[pages.fault_base >> page_shift] );
        /* A new allocation crossing a directory boundary must remain visible
         * to both generations of the translator through protection changes. */
        CHECK( !table[boundary - 1] && !table[boundary] );
        CHECK( alloc_pages_vprot( span, page_size * 2 ) );
        set_page_vprot( span, page_size * 2, VPROT_READ | VPROT_COMMITTED | VPROT_GUARD );
        CHECK( table[boundary - 1] == (VPROT_READ | VPROT_COMMITTED | VPROT_GUARD) );
        CHECK( table[boundary] == table[boundary - 1] );
        CHECK( &pages_vprot[boundary >> pages_vprot_shift][0] == &table[boundary] );
        set_page_vprot( span, page_size, VPROT_READ | VPROT_WRITE | VPROT_COMMITTED );
        CHECK( table[boundary - 1] & VPROT_WRITE );
        CHECK( table[boundary] & VPROT_GUARD );
        set_page_vprot( span, page_size * 2, 0 );
        CHECK( !table[boundary - 1] && !table[boundary] );
    }
#endif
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
    /* A failed TEB commit must neither consume its slot nor retain the lock.
     * The shared data view cannot accept a private read/write commit. */
    teb_block = user_shared_data;
    teb_block_size = page_size;
    teb_block_pos = 1;
    for (int i = 0; i < 3; ++i)
    {
        struct thread_data extra = {0};
        CHECK( virtual_alloc_teb( &extra ) != STATUS_SUCCESS );
        CHECK( !extra.teb && teb_block_pos == 1 );
    }
    CHECK( !munmap( rw, host_page_size ) );
    fclose( fp );
    printf( "PASS virtual.c native x64 contract, host pages %lu, PE not executed\n", (unsigned long)host_page_size );
    return 0;
}

/* Exercise only native address arithmetic and view management here. */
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
    if (host_page_size == 16384)
    {
        /* init_teb uses a temporary StackBase of ~0 until creation of the
         * native stack. This allocation is a data view, not a thread stack. */
        thread->teb->Tib.StackBase = NULL;
        umeshu_guest_subpages_v1 subpages;
        EXCEPTION_RECORD rec = {0};
        BYTE buffer[16];
        SIZE_T done;
        ULONG page_index = guest_wow_address( ptr ) >> 12;
        char *target = (char *)ptr + page_size;
        char *alias_end = (char *)alias->base + page_size;

        /* The backing view occupies a whole host page. Windows can only
         * read the first 4 KiB, even through NtReadVirtualMemory. */
        ((BYTE *)rw)[page_size - 1] = 0xab;
        memset( buffer, 0xcd, sizeof(buffer) );
        CHECK( NtReadVirtualMemory( NtCurrentProcess(), alias_end - 1, buffer, sizeof(buffer), &done )
               == STATUS_PARTIAL_COPY );
        CHECK( done == 1 && buffer[0] == 0xab && buffer[1] == 0xcd );
        CHECK( NtReadVirtualMemory( NtCurrentProcess(), alias_end, buffer, sizeof(buffer), &done )
               == STATUS_PARTIAL_COPY && !done );
        CHECK( !__wine_umeshu_guest_layout( (void *)&subpages, sizeof(subpages), UMESHU_GUEST_SUBPAGE_ABI ) );
        CHECK( subpages.instance_id == guest_layout.instance_id && subpages.generation == guest_layout.generation );
        CHECK( subpages.protections == (UINT_PTR)guest_subpages && subpages.fault_base == guest_window_base + limit_4g );
        CHECK( !get_host_page_vprot( (void *)(subpages.fault_base + guest_wow_address( ptr )) ) );
        CHECK( __wine_umeshu_guest_layout( (void *)&subpages, sizeof(subpages) - 1, UMESHU_GUEST_SUBPAGE_ABI ) ==
               STATUS_INFO_LENGTH_MISMATCH );
        /* Retain the writable sibling. Two contiguous guards must each fire
         * exactly once, even though they share a host page with that sibling. */
        set_page_vprot( target, 2 * page_size, VPROT_COMMITTED | VPROT_READ | VPROT_WRITE | VPROT_GUARD );
        set_page_vprot( target + 2 * page_size, page_size, VPROT_COMMITTED );
        CHECK( !mprotect_range( ptr, host_page_size, 0, 0 ) );
        CHECK( get_unix_prot( get_host_page_vprot( ptr ) ) & PROT_WRITE );
        *(volatile BYTE *)ptr = 19;
        CHECK( NtReadVirtualMemory( NtCurrentProcess(), target - 1, buffer, sizeof(buffer), &done )
               == STATUS_PARTIAL_COPY && done == 1 );
        CHECK( NtReadVirtualMemory( NtCurrentProcess(), target, buffer, sizeof(buffer), &done )
               == STATUS_PARTIAL_COPY && !done );
        CHECK( NtReadVirtualMemory( NtCurrentProcess(), target + 2 * page_size, buffer, sizeof(buffer), &done )
               == STATUS_PARTIAL_COPY && !done );
        CHECK( guest_subpages[page_index + 1] & VPROT_GUARD );
        CHECK( guest_subpages[page_index + 2] & VPROT_GUARD );
        CHECK( guest_subpages[page_index + 3] == VPROT_COMMITTED );
        rec.NumberParameters = 2;
        rec.ExceptionInformation[0] = EXCEPTION_READ_FAULT;
        rec.ExceptionInformation[1] = (ULONG_PTR)target + limit_4g + 7;
        CHECK( virtual_handle_fault( thread, &rec, &rec ) == STATUS_GUARD_PAGE_VIOLATION );
        CHECK( rec.ExceptionCode == STATUS_GUARD_PAGE_VIOLATION );
        CHECK( rec.ExceptionInformation[0] == EXCEPTION_READ_FAULT );
        CHECK( !(guest_subpages[page_index + 1] & VPROT_GUARD) );
        CHECK( guest_subpages[page_index + 2] & VPROT_GUARD );
        CHECK( virtual_handle_fault( thread, &rec, &rec ) == STATUS_ACCESS_VIOLATION );
        /* An atomic write can first raise a host read fault. Its window
         * still identifies a write for the guest's exception record. */
        rec.ExceptionInformation[1] += limit_4g + page_size;
        CHECK( virtual_handle_fault( thread, &rec, &rec ) == STATUS_GUARD_PAGE_VIOLATION );
        CHECK( rec.ExceptionInformation[0] == EXCEPTION_WRITE_FAULT );
        CHECK( !(guest_subpages[page_index + 2] & VPROT_GUARD) );
        CHECK( *(volatile BYTE *)ptr == 19 );
        CHECK( !get_host_page_vprot( (void *)rec.ExceptionInformation[1] ) );
        puts( "PASS 4 KiB metadata, independent one-shot guards and 16 KiB writable sibling" );
    }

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
        /* Only the relocated, explicitly experimental layout can opt in. */
        guest_relocated = FALSE;
        prepare_guest_window( IMAGE_FILE_MACHINE_I386 );
        return 2; /* should have terminated with guest_page_protection */
    }
    return 2;
}
