/*
 * PROJECT:     NocturnalOS Memory Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     AVL tree of address ranges (VADs, sections, secured ranges)
 * COPYRIGHT:   Copyright 2026 Nasralvchugun
 */

/* INCLUDES ******************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

#include "mi.h"

/*
 * The table's BalancedRoot is a sentinel: its parent is itself and the real
 * root hangs off its right child. Each node keeps its balance (-1, 0, +1) in
 * the two low bits of its parent pointer.
 */

/* NODE FIELD HELPERS ********************************************************/

#define MiAvlSentinel(Table)                (&(Table)->BalancedRoot)
#define MiAvlRoot(Table)                    ((Table)->BalancedRoot.RightChild)

FORCEINLINE
BOOLEAN
MiIsSentinel(_In_ PMMADDRESS_NODE Node)
{
    return (MI_GET_AVL_PARENT(Node) == Node);
}

FORCEINLINE
VOID
MiSetParent(_Inout_ PMMADDRESS_NODE Node, _In_ PMMADDRESS_NODE Parent)
{
    Node->u1.Parent = (PMMADDRESS_NODE)((ULONG_PTR)Parent |
                                        ((ULONG_PTR)Node->u1.Parent & 3));
}

FORCEINLINE
VOID
MiSetBalance(_Inout_ PMMADDRESS_NODE Node, _In_ LONG Balance)
{
    Node->u1.Parent = (PMMADDRESS_NODE)((ULONG_PTR)MI_GET_AVL_PARENT(Node) |
                                        ((ULONG_PTR)Balance & 3));
}

FORCEINLINE
VOID
MiReplaceChild(_Inout_ PMMADDRESS_NODE Parent,
               _In_ PMMADDRESS_NODE OldChild,
               _In_opt_ PMMADDRESS_NODE NewChild)
{
    if (Parent->LeftChild == OldChild)
    {
        Parent->LeftChild = NewChild;
    }
    else
    {
        ASSERT(Parent->RightChild == OldChild);
        Parent->RightChild = NewChild;
    }
}

/* ROTATIONS *****************************************************************/

//
// Rotate Node above its parent, keeping the in-order sequence
//
static
VOID
MiPromoteNode(_Inout_ PMMADDRESS_NODE Node)
{
    PMMADDRESS_NODE Parent, GrandParent;

    Parent = MI_GET_AVL_PARENT(Node);
    GrandParent = MI_GET_AVL_PARENT(Parent);

    if (Parent->LeftChild == Node)
    {
        Parent->LeftChild = Node->RightChild;
        if (Node->RightChild) MiSetParent(Node->RightChild, Parent);
        Node->RightChild = Parent;
    }
    else
    {
        ASSERT(Parent->RightChild == Node);
        Parent->RightChild = Node->LeftChild;
        if (Node->LeftChild) MiSetParent(Node->LeftChild, Parent);
        Node->LeftChild = Parent;
    }

    MiSetParent(Parent, Node);
    MiReplaceChild(GrandParent, Parent, Node);
    MiSetParent(Node, GrandParent);
}

//
// Node is out of balance by two on the side given by its current balance.
// Returns TRUE when the subtree height did not change (deletion only).
//
static
BOOLEAN
MiRebalanceNode(_Inout_ PMMADDRESS_NODE Node)
{
    PMMADDRESS_NODE Child, GrandChild;
    LONG Side, ChildBalance, GrandBalance;

    Side = MI_GET_AVL_BALANCE(Node);
    ASSERT((Side == -1) || (Side == 1));

    Child = (Side < 0) ? Node->LeftChild : Node->RightChild;
    ChildBalance = MI_GET_AVL_BALANCE(Child);

    if (ChildBalance == Side)
    {
        //
        // Single rotation
        //
        MiPromoteNode(Child);
        MiSetBalance(Child, 0);
        MiSetBalance(Node, 0);
        return FALSE;
    }

    if (ChildBalance == -Side)
    {
        //
        // Double rotation through the inner grandchild
        //
        GrandChild = (Side < 0) ? Child->RightChild : Child->LeftChild;
        GrandBalance = MI_GET_AVL_BALANCE(GrandChild);

        MiPromoteNode(GrandChild);
        MiPromoteNode(GrandChild);

        MiSetBalance(Node, (GrandBalance == Side) ? -Side : 0);
        MiSetBalance(Child, (GrandBalance == -Side) ? Side : 0);
        MiSetBalance(GrandChild, 0);
        return FALSE;
    }

    //
    // Child is balanced: only possible after a deletion. One rotation fixes
    // the node and the subtree keeps its height.
    //
    MiPromoteNode(Child);
    MiSetBalance(Child, -Side);
    return TRUE;
}

/* SEARCH ********************************************************************/

MI_TABLE_SEARCH_RESULT
NTAPI
MiFindNodeOrParent(
    _In_ PMM_AVL_TABLE Table,
    _In_ ULONG_PTR StartingVpn,
    _Out_ PMMADDRESS_NODE *NodeOrParent)
{
    PMMADDRESS_NODE Node, Child;

    Node = MiAvlRoot(Table);
    if (!Node) return MiTableEmptyTree;

    for (;;)
    {
        if (StartingVpn < Node->StartingVpn)
        {
            Child = Node->LeftChild;
            if (!Child)
            {
                *NodeOrParent = Node;
                return MiTableInsertAsLeft;
            }
        }
        else if (StartingVpn > Node->EndingVpn)
        {
            Child = Node->RightChild;
            if (!Child)
            {
                *NodeOrParent = Node;
                return MiTableInsertAsRight;
            }
        }
        else
        {
            *NodeOrParent = Node;
            return MiTableFoundNode;
        }

        Node = Child;
    }
}

PMMADDRESS_NODE
NTAPI
MiLocateAddressInTree(
    _In_ ULONG_PTR Vpn,
    _In_ PMM_AVL_TABLE Table)
{
    PMMADDRESS_NODE Node;

    //
    // Most lookups hit the same node as the previous one
    //
    Node = (PMMADDRESS_NODE)Table->NodeHint;
    if (Node && (Vpn >= Node->StartingVpn) && (Vpn <= Node->EndingVpn)) return Node;

    if (MiFindNodeOrParent(Table, Vpn, &Node) != MiTableFoundNode) return NULL;

    Table->NodeHint = Node;
    return Node;
}

PMMADDRESS_NODE
NTAPI
MiCheckForConflictingNode(
    _In_ ULONG_PTR StartVpn,
    _In_ ULONG_PTR EndVpn,
    _In_ PMM_AVL_TABLE Table)
{
    PMMADDRESS_NODE Node = MiAvlRoot(Table);

    while (Node)
    {
        if (Node->EndingVpn < StartVpn)
        {
            Node = Node->RightChild;
        }
        else if (Node->StartingVpn > EndVpn)
        {
            Node = Node->LeftChild;
        }
        else
        {
            return Node;
        }
    }

    return NULL;
}

/* ITERATION *****************************************************************/

PMMADDRESS_NODE
NTAPI
MiGetFirstNode(
    _In_ PMM_AVL_TABLE Table)
{
    PMMADDRESS_NODE Node = MiAvlRoot(Table);

    if (!Node) return NULL;
    while (Node->LeftChild) Node = Node->LeftChild;
    return Node;
}

static
PMMADDRESS_NODE
MiGetLastNode(
    _In_ PMM_AVL_TABLE Table)
{
    PMMADDRESS_NODE Node = MiAvlRoot(Table);

    if (!Node) return NULL;
    while (Node->RightChild) Node = Node->RightChild;
    return Node;
}

PMMADDRESS_NODE
NTAPI
MiGetNextNode(
    _In_ PMMADDRESS_NODE Node)
{
    PMMADDRESS_NODE Parent;

    if (Node->RightChild)
    {
        Node = Node->RightChild;
        while (Node->LeftChild) Node = Node->LeftChild;
        return Node;
    }

    //
    // Climb until we arrive from a left child. The root is the sentinel's
    // right child, so the climb ends at the sentinel for the last node.
    //
    Parent = MI_GET_AVL_PARENT(Node);
    while (Parent != Node)
    {
        if (Parent->LeftChild == Node) return Parent;
        Node = Parent;
        Parent = MI_GET_AVL_PARENT(Node);
    }

    return NULL;
}

PMMADDRESS_NODE
NTAPI
MiGetPreviousNode(
    _In_ PMMADDRESS_NODE Node)
{
    PMMADDRESS_NODE Parent;

    if (Node->LeftChild)
    {
        Node = Node->LeftChild;
        while (Node->RightChild) Node = Node->RightChild;
        return Node;
    }

    Parent = MI_GET_AVL_PARENT(Node);
    while (!MiIsSentinel(Parent))
    {
        if (Parent->RightChild == Node) return Parent;
        Node = Parent;
        Parent = MI_GET_AVL_PARENT(Node);
    }

    return NULL;
}

/* INSERTION *****************************************************************/

VOID
NTAPI
MiInsertNode(
    _In_ PMM_AVL_TABLE Table,
    _In_ PMMADDRESS_NODE NewNode,
    _In_ PMMADDRESS_NODE Parent,
    _In_ MI_TABLE_SEARCH_RESULT Result)
{
    PMMADDRESS_NODE Node;
    LONG Side;

    ASSERT(Result != MiTableFoundNode);

    NewNode->LeftChild = NULL;
    NewNode->RightChild = NULL;
    Table->NumberGenericTableElements++;

    if (Result == MiTableEmptyTree)
    {
        //
        // Sentinel's parent is itself and its balance is zero
        //
        Table->BalancedRoot.u1.Parent = &Table->BalancedRoot;
        Table->BalancedRoot.RightChild = NewNode;
        NewNode->u1.Parent = &Table->BalancedRoot;
        Table->DepthOfTree = 1;
        Table->NodeHint = NewNode;
        return;
    }

    NewNode->u1.Parent = Parent;
    if (Result == MiTableInsertAsLeft)
    {
        ASSERT(Parent->LeftChild == NULL);
        Parent->LeftChild = NewNode;
    }
    else
    {
        ASSERT(Parent->RightChild == NULL);
        Parent->RightChild = NewNode;
    }

    //
    // Walk up adjusting balances until a node absorbs the extra height
    //
    Node = NewNode;
    while (!MiIsSentinel(Parent))
    {
        Side = (Parent->LeftChild == Node) ? -1 : 1;

        if (MI_GET_AVL_BALANCE(Parent) == 0)
        {
            MiSetBalance(Parent, Side);
            Node = Parent;
            Parent = MI_GET_AVL_PARENT(Parent);
            continue;
        }

        if (MI_GET_AVL_BALANCE(Parent) != Side)
        {
            MiSetBalance(Parent, 0);
            return;
        }

        (VOID)MiRebalanceNode(Parent);
        return;
    }

    //
    // The height change reached the root
    //
    if (Table->DepthOfTree < 31) Table->DepthOfTree++;
}

/* DELETION ******************************************************************/

VOID
NTAPI
MiRemoveNode(
    _In_ PMM_AVL_TABLE Table,
    _In_ PMMADDRESS_NODE Node)
{
    PMMADDRESS_NODE EasyDelete, Parent, Child, Up;
    LONG Side;

    ASSERT(Table->NumberGenericTableElements != 0);

    //
    // A node with two children is replaced by its in-order neighbour on the
    // heavier side, which has at most one child
    //
    if (!Node->LeftChild || !Node->RightChild)
    {
        EasyDelete = Node;
    }
    else if (MI_GET_AVL_BALANCE(Node) > 0)
    {
        EasyDelete = Node->RightChild;
        while (EasyDelete->LeftChild) EasyDelete = EasyDelete->LeftChild;
    }
    else
    {
        EasyDelete = Node->LeftChild;
        while (EasyDelete->RightChild) EasyDelete = EasyDelete->RightChild;
    }

    //
    // Unlink the easy node
    //
    Parent = MI_GET_AVL_PARENT(EasyDelete);
    Child = EasyDelete->LeftChild ? EasyDelete->LeftChild : EasyDelete->RightChild;

    if (Parent->LeftChild == EasyDelete)
    {
        Side = -1;
        Parent->LeftChild = Child;
    }
    else
    {
        Side = 1;
        Parent->RightChild = Child;
    }
    if (Child) MiSetParent(Child, Parent);

    //
    // Put the easy node in the place of the node being removed
    //
    if (EasyDelete != Node)
    {
        EasyDelete->u1.Parent = Node->u1.Parent;
        EasyDelete->LeftChild = Node->LeftChild;
        EasyDelete->RightChild = Node->RightChild;
        if (EasyDelete->LeftChild) MiSetParent(EasyDelete->LeftChild, EasyDelete);
        if (EasyDelete->RightChild) MiSetParent(EasyDelete->RightChild, EasyDelete);
        MiReplaceChild(MI_GET_AVL_PARENT(Node), Node, EasyDelete);

        if (Parent == Node) Parent = EasyDelete;
    }

    //
    // Walk up while subtrees lose height
    //
    while (!MiIsSentinel(Parent))
    {
        if (MI_GET_AVL_BALANCE(Parent) == Side)
        {
            MiSetBalance(Parent, 0);
        }
        else if (MI_GET_AVL_BALANCE(Parent) == 0)
        {
            MiSetBalance(Parent, -Side);
            break;
        }
        else
        {
            if (MiRebalanceNode(Parent)) break;

            //
            // The rotation moved Parent down; continue from the new subtree root
            //
            Parent = MI_GET_AVL_PARENT(Parent);
        }

        Up = MI_GET_AVL_PARENT(Parent);
        if (MiIsSentinel(Up))
        {
            if (Table->DepthOfTree) Table->DepthOfTree--;
            break;
        }

        Side = (Up->LeftChild == Parent) ? -1 : 1;
        Parent = Up;
    }

    Table->NumberGenericTableElements--;
    if (Table->NumberGenericTableElements == 0) Table->DepthOfTree = 0;

    if (Table->NodeHint == Node) Table->NodeHint = MiAvlRoot(Table);
    if (Table->NodeFreeHint == Node) Table->NodeFreeHint = NULL;

    Node->u1.Parent = NULL;
    Node->LeftChild = NULL;
    Node->RightChild = NULL;
}

/* FREE RANGE SEARCH *********************************************************/

NTSTATUS
NTAPI
MiFindEmptyAddressRangeInTree(
    _In_ SIZE_T SizeOfRange,
    _In_ ULONG_PTR Alignment,
    _In_ PMM_AVL_TABLE Table,
    _In_ ULONG_PTR LowestAddress,
    _In_ ULONG_PTR HighestAddress,
    _Out_ PULONG_PTR Base)
{
    PMMADDRESS_NODE Node;
    ULONG_PTR Candidate, NodeStart, NodeEnd;

    ASSERT((Alignment & (Alignment - 1)) == 0);
    if (!SizeOfRange || (SizeOfRange > HighestAddress)) return STATUS_NO_MEMORY;

    Candidate = ALIGN_UP_BY(LowestAddress, Alignment);
    if (Candidate < LowestAddress) return STATUS_NO_MEMORY;

    //
    // First fit, walking the ranges in ascending order
    //
    for (Node = MiGetFirstNode(Table); Node; Node = MiGetNextNode(Node))
    {
        NodeStart = Node->StartingVpn << PAGE_SHIFT;
        NodeEnd = (Node->EndingVpn + 1) << PAGE_SHIFT;

        if (NodeEnd <= Candidate) continue;
        if ((NodeStart > Candidate) && ((NodeStart - Candidate) >= SizeOfRange)) break;

        Candidate = ALIGN_UP_BY(NodeEnd, Alignment);
        if ((Candidate < NodeEnd) || (Candidate > HighestAddress)) return STATUS_NO_MEMORY;
    }

    if ((Candidate + SizeOfRange < Candidate) ||
        ((Candidate + SizeOfRange - 1) > HighestAddress))
    {
        return STATUS_NO_MEMORY;
    }

    *Base = Candidate;
    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
MiFindEmptyAddressRangeDownTree(
    _In_ SIZE_T SizeOfRange,
    _In_ ULONG_PTR HighestAddressToEndAt,
    _In_ ULONG_PTR Alignment,
    _In_ PMM_AVL_TABLE Table,
    _In_ ULONG_PTR LowestAddress,
    _Out_ PULONG_PTR Base)
{
    PMMADDRESS_NODE Node;
    ULONG_PTR Candidate, NodeStart, NodeEnd;

    ASSERT((Alignment & (Alignment - 1)) == 0);
    if (!SizeOfRange || (SizeOfRange - 1 > HighestAddressToEndAt)) return STATUS_NO_MEMORY;

    Candidate = ALIGN_DOWN_BY(HighestAddressToEndAt - (SizeOfRange - 1), Alignment);
    if (Candidate < LowestAddress) return STATUS_NO_MEMORY;

    //
    // Highest fit, walking the ranges in descending order
    //
    for (Node = MiGetLastNode(Table); Node; Node = MiGetPreviousNode(Node))
    {
        NodeStart = Node->StartingVpn << PAGE_SHIFT;
        NodeEnd = (Node->EndingVpn + 1) << PAGE_SHIFT;

        if (NodeStart >= Candidate + SizeOfRange) continue;
        if (NodeEnd <= Candidate) break;

        if (NodeStart < SizeOfRange) return STATUS_NO_MEMORY;
        Candidate = ALIGN_DOWN_BY(NodeStart - SizeOfRange, Alignment);
        if (Candidate < LowestAddress) return STATUS_NO_MEMORY;
    }

    *Base = Candidate;
    return STATUS_SUCCESS;
}

/* VALIDATION ****************************************************************/

static
LONG
MiCheckAvlSubtree(
    _In_opt_ PMMADDRESS_NODE Node,
    _In_ PMMADDRESS_NODE Parent,
    _Inout_ PULONG_PTR Count)
{
    LONG LeftHeight, RightHeight;

    if (!Node) return 0;

    if (MI_GET_AVL_PARENT(Node) != Parent) return -1;
    if (Node->StartingVpn > Node->EndingVpn) return -1;
    if (Node->LeftChild && (Node->LeftChild->EndingVpn >= Node->StartingVpn)) return -1;
    if (Node->RightChild && (Node->RightChild->StartingVpn <= Node->EndingVpn)) return -1;

    LeftHeight = MiCheckAvlSubtree(Node->LeftChild, Node, Count);
    if (LeftHeight < 0) return -1;
    RightHeight = MiCheckAvlSubtree(Node->RightChild, Node, Count);
    if (RightHeight < 0) return -1;

    if ((RightHeight - LeftHeight) != MI_GET_AVL_BALANCE(Node)) return -1;

    (*Count)++;
    return max(LeftHeight, RightHeight) + 1;
}

BOOLEAN
NTAPI
MiCheckAvlTable(
    _In_ PMM_AVL_TABLE Table)
{
    ULONG_PTR Count = 0;

    if (!MiAvlRoot(Table)) return (Table->NumberGenericTableElements == 0);

    if (MiCheckAvlSubtree(MiAvlRoot(Table), &Table->BalancedRoot, &Count) < 0) return FALSE;
    return (Count == Table->NumberGenericTableElements);
}

/* EOF */
