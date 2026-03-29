#include <ntddk.h>
#include <intrin.h>

#include "paging.h"

PVOID gShellCodeBuffer = NULL;
BYTE gShellCode[] =
{
    0x48, 0xC7, 0xC0, 0x39, 0x05, 0x00, 0x00, // mov rax, 1337
    0xC3                                      // return
};

PVOID gDecoyShellCodeBuffer = NULL;
BYTE gDecoyShellCode[] = 
{
    0x48, 0xC7, 0xC0, 0x00, 0x00, 0x00, 0x00, // mov rax, 0
    0xC3                                      // return
};

typedef ULONG64(*ShellCodeFunk)();

/**
* Allocates a buffer in kernel memory and copies the provided shellcode into it.
* 
* @param DestinationBuffer Pointer to a variable that will receive the address of the allocated buffer.
* @param SourceBuffer      Pointer to the shellcode to be copied.
* @param BufferSize        Size of the shellcode in bytes.
* 
* @return TRUE if the buffer was successfully allocated and the shellcode copied; FALSE otherwise.
*/
BOOL 
NvAllocateAndCopyBuffer(
    _In_ PVOID* DestinationBuffer,
    _In_ PBYTE  SourceBuffer,
    _In_ SIZE_T BufferSize
)
{
    if( !DestinationBuffer || !SourceBuffer || BufferSize == 0 )
    {
        DbgPrint("Invalid parameters for NvAllocateAndCopyBuffer\n");
        return FALSE;
	}

    ULONG64 AlignedBufferSize = MM_PAGE_SIZE;
    if (BufferSize > MM_PAGE_SIZE)
    {
        AlignedBufferSize = BufferSize;
    }

	*DestinationBuffer = ExAllocatePool2( POOL_FLAG_NON_PAGED_EXECUTE, AlignedBufferSize, 'scb1' );
    if ( *DestinationBuffer == NULL )
    {
        DbgPrint("Failed to allocate memory for destination buffer\n");
        return FALSE;
    }
    RtlZeroMemory( *DestinationBuffer, AlignedBufferSize );
    RtlCopyMemory( *DestinationBuffer, SourceBuffer, BufferSize );

	return TRUE;
}

/**
* Goddamn hate the stupid physical address union
*/
PVOID
NvGetVirtualForPhysical(
    ULONG64 PhysicalAddress
)
{
    PHYSICAL_ADDRESS Address = { 0 };
    Address.QuadPart = PhysicalAddress;
    return MmGetVirtualForPhysical( Address );
}

/**
* Checks against nullptr and makes sure entry is present within a table.
* 
* @param PageTable        A pointer to a page table, i.e. pdpt, or pdt...
* @param TableEntryIndex  Interger to index the page table to get the entry.
* 
* @return TRUE if the entry is present; FALSE otherwise.
*/
BOOL 
NvValidatePageTable(
    _In_ PMM_PTE_DESCRIPTOR PageTable,
    _In_ ULONG64            TableEntryIndex
)
{
    if( PageTable == NULL )
    {
        return FALSE;
    }

    if( !PageTable[TableEntryIndex].Present )
    {
        return FALSE;
    }

    return TRUE;
}

/**
* Assumes 4KiB pages. Gets the virtual PTE from an address.
*/
BOOL
NvGetAddressPte(
    _In_  ULONG64   Address,
    _Out_ PMM_PTE_DESCRIPTOR* PteDescriptor
)
{
    if ( !PteDescriptor )
    {
        DbgPrint("Invalid parameters for NvGetAddressPte\n");
        return FALSE;
	}

    MM_VIRTUAL_ADDRESS BufferVirtual = { .Value = (ULONG64)Address };
         
    PMM_PTE_DESCRIPTOR Pml4 = (PMM_PTE_DESCRIPTOR)NvGetVirtualForPhysical( __readcr3( ) );
    if( !NvValidatePageTable( Pml4, BufferVirtual.Pml4Index ) )
    {
        DbgPrint("Invalid PML4 entry\n");
        return FALSE;
	}

    PMM_PTE_DESCRIPTOR Pdpt = (PMM_PTE_DESCRIPTOR)NvGetVirtualForPhysical( Pml4[BufferVirtual.Pml4Index].PageFrameNumber << MM_PAGE_SHIFT );
    if( !NvValidatePageTable( Pdpt, BufferVirtual.PdptIndex ) )
    {
        DbgPrint("Invalid PDPT entry\n");
		return FALSE;
    }

	PMM_PTE_DESCRIPTOR Pdt = (PMM_PTE_DESCRIPTOR)NvGetVirtualForPhysical( Pdpt[BufferVirtual.PdptIndex].PageFrameNumber << MM_PAGE_SHIFT );
    if ( !NvValidatePageTable( Pdt, BufferVirtual.PdIndex ) )
    {
		DbgPrint("Invalid PDT entry\n");
        return FALSE;
    }

    PMM_PTE_DESCRIPTOR Pt = (PMM_PTE_DESCRIPTOR)NvGetVirtualForPhysical( Pdt[BufferVirtual.PdIndex].PageFrameNumber << MM_PAGE_SHIFT );
    if ( !NvValidatePageTable( Pt, BufferVirtual.PtIndex ) )
	{
        DbgPrint("Invalid PT entry\n");
        return FALSE;
	}

	*PteDescriptor = &Pt[BufferVirtual.PtIndex];

    return TRUE;
}

VOID
NoMoreVirtualPoCUnload(
    _In_ PDRIVER_OBJECT DriverObject
)
{
    UNREFERENCED_PARAMETER(DriverObject);

    if ( gShellCodeBuffer )
    {
        ExFreePoolWithTag( gShellCodeBuffer, 'scb1');
        gShellCodeBuffer = NULL;
	}

    if ( gDecoyShellCodeBuffer )
    {
        ExFreePoolWithTag( gDecoyShellCodeBuffer, 'scb1');
        gDecoyShellCodeBuffer = NULL;
    }

    DbgPrint("NoMoreVirtualPoC Driver Unloaded\n");
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    UNREFERENCED_PARAMETER(RegistryPath);

    DbgPrint("NoMoreVirtualPoC Driver Loaded\n");

    // Set up unload routine
    DriverObject->DriverUnload = NoMoreVirtualPoCUnload;

	if( !NvAllocateAndCopyBuffer( &gShellCodeBuffer, gShellCode, sizeof(gShellCode) ) )
    {
        DbgPrint("Failed to allocate and copy shellcode buffer\n");
        return STATUS_INSUFFICIENT_RESOURCES;
	}
    
    if ( !NvAllocateAndCopyBuffer( &gDecoyShellCodeBuffer, gDecoyShellCode, sizeof(gDecoyShellCode) ) )
    {
        DbgPrint("Failed to allocate and copy decoy shellcode buffer\n");
        ExFreePoolWithTag( gDecoyShellCodeBuffer, 'scb1' );
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    PMM_PTE_DESCRIPTOR ShellCodePteDescriptor = NULL;
	if ( !NvGetAddressPte( (ULONG64)gShellCodeBuffer, &ShellCodePteDescriptor ) )
    {
        DbgPrint("Failed to get PTE for shellcode buffer\n");
		return STATUS_UNSUCCESSFUL;
    }

    PMM_PTE_DESCRIPTOR DecoyShellCodePteDescriptor = NULL;
    if( !NvGetAddressPte( (ULONG64)gDecoyShellCodeBuffer, &DecoyShellCodePteDescriptor ) )
    {
		DbgPrint("Failed to get PTE for decoy shellcode buffer\n");
        return STATUS_UNSUCCESSFUL;
	}

    ULONG64 NewPteValue = (ShellCodePteDescriptor->Value & ~( ((1ull << 36) - 1) << MM_PAGE_SHIFT)) | (DecoyShellCodePteDescriptor->PageFrameNumber << MM_PAGE_SHIFT);

	DbgPrint("Original ShellCode return %llu\n", ((ShellCodeFunk)gShellCodeBuffer)() );

	ShellCodePteDescriptor->Value = NewPteValue;
    __invlpg(gShellCodeBuffer);

    DbgPrint("Hijacked ShellCode return %llu\n", ((ShellCodeFunk)gShellCodeBuffer)() );

    return STATUS_SUCCESS;
}