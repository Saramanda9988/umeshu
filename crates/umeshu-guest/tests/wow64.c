/* Host-side execution of the actual PE thunk source, with only the receiving
 * NtRead/WriteVirtualMemory calls and process identity supplied by this test.
 * The linker drops unrelated thunks and their Windows imports. */
#include "virtual.c"

#define CHECK(test) do { if (!(test)) __builtin_trap(); } while (0)
umeshu_guest_layout_v1 wow64_layout = {
    UMESHU_GUEST_ABI_VERSION, sizeof(wow64_layout), 1, 2, 0, UMESHU_GUEST_WINDOW_SIZE,
    UMESHU_GUEST_SHARED_ADDRESS, 32, UMESHU_GUEST_WINDOW, UMESHU_GUEST_FIXED, 4096, 4096, 65536
};
static ULONG *expected_local;
static const void *expected_target;
static unsigned int calls;

BOOLEAN WINAPI RtlIsCurrentProcess( HANDLE p ) { return p == NtCurrentProcess(); }
void WINAPI RtlRaiseStatus( NTSTATUS status ) { __builtin_trap(); }

NTSTATUS WINAPI NtReadVirtualMemory( HANDLE process, const void *addr, void *buf, SIZE_T size, SIZE_T *count )
{
    CHECK( addr == expected_target && buf == expected_local && size == sizeof(ULONG) );
    *count = size;
    *(ULONG *)buf = 42;
    ++calls;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtWriteVirtualMemory( HANDLE process, void *addr, const void *buf, SIZE_T size, SIZE_T *count )
{
    CHECK( addr == expected_target && buf == expected_local && size == sizeof(ULONG) );
    CHECK( *(const ULONG *)buf == 42 );
    *count = size;
    ++calls;
    return STATUS_SUCCESS;
}

int main(void)
{
    ULONG value, count, len, output;
    UINT words[] = {0x400000, 5, 0xff, 0xffffffff}, *args = words;
    UINT io[] = {0xffffffff, 0x400000, 0, sizeof(value), 0};
    void *host, *decoded;
    UNICODE_STRING str;
    UNICODE_STRING32 input = {2, 4, 0x100002};

    CHECK( guest_ptr( 0x1234 ) == ULongToPtr( 0x1234 ) );
    wow64_layout.base = (ULONG_PTR)&value & ~(UMESHU_GUEST_WINDOW_SIZE - 1);
    CHECK( guest_window_active() && umeshu_guest_validate( &wow64_layout ) == UMESHU_GUEST_OK );
    host = get_buffer( &args, &len );
    CHECK( (ULONG_PTR)host == wow64_layout.base + 0x400000 && len == 5 );
    CHECK( get_ulong( &args ) == 0xff && get_handle( &args ) == NtCurrentProcess() );
    CHECK( guest_addr( host ) == 0x400000 && !guest_ptr( 0 ) );
    CHECK( unicode_str_32to64( &str, &input )->Buffer == guest_ptr( 0x100002 ) );
    CHECK( str.Length == 2 && str.MaximumLength == 4 );
    put_target_addr( NtCurrentProcess(), &output, host, 5 );
    CHECK( output == 0x400000 );
    CHECK( *target_addr_32to64( NtCurrentProcess(), &decoded, &output ) == host );
    CHECK( *target_addr_32to64( ULongToHandle( 9 ), &decoded, &output ) == ULongToPtr( output ) );
    put_target_addr( ULongToHandle( 9 ), &output, ULongToPtr( 0x123456 ), 5 );
    CHECK( output == 0x123456 );

    expected_local = &value;
    expected_target = host;
    io[2] = guest_addr( &value );
    io[4] = guest_addr( &count );
    CHECK( !wow64_NtReadVirtualMemory( io ) && value == 42 && count == 4 );
    CHECK( !wow64_NtWriteVirtualMemory( io ) && count == 4 );
    io[0] = 9;
    expected_target = ULongToPtr( 0x400000 );
    CHECK( !wow64_NtReadVirtualMemory( io ) && value == 42 && count == 4 );
    CHECK( !wow64_NtWriteVirtualMemory( io ) && count == 4 );
    io[1] = 0xfffffffe;
    CHECK( wow64_NtReadVirtualMemory( io ) == STATUS_ACCESS_VIOLATION );
    CHECK( calls == 4 );
    return 0;
}
