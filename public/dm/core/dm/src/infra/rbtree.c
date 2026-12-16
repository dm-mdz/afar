/**
 ******************************************************************************
 * @file    rbtree.c
 * @author  MDZ
 * @version 0.1.0
 * @brief   dm Linux 内核风格侵入式红黑树实现（零堆分配、O(log N) 插删复衡与 O(1) 原地替换）。
 ******************************************************************************
 */

#include <dm/rbtree.h>

#define DM__RB_RED ((uintptr_t)0u)
#define DM__RB_BLACK ((uintptr_t)1u)
#define DM__RB_COLOR_MASK ((uintptr_t)1u)

static inline bool_t dm__rb_ptr_aligned(dm_in const dm_rb_node_st *pstNode)
{
  return (0u == (((uintptr_t)pstNode) & DM__RB_COLOR_MASK)) ? DM_TRUE : DM_FALSE;
}

static inline dm_rb_node_st *dm__rb_parent(dm_in const dm_rb_node_st *pstNode)
{
  return (dm_rb_node_st *)(pstNode->uParentColor & (~DM__RB_COLOR_MASK));
}

static inline uintptr_t dm__rb_color(dm_in const dm_rb_node_st *pstNode)
{
  return pstNode->uParentColor & DM__RB_COLOR_MASK;
}

static inline bool_t dm__rb_is_red(dm_in const dm_rb_node_st *pstNode)
{
  return ((NULL != pstNode) && (DM__RB_RED == dm__rb_color(pstNode))) ? DM_TRUE : DM_FALSE;
}

static inline bool_t dm__rb_is_black(dm_in const dm_rb_node_st *pstNode)
{
  return ((NULL == pstNode) || (DM__RB_BLACK == dm__rb_color(pstNode))) ? DM_TRUE : DM_FALSE;
}

static inline void dm__rb_set_parent(dm_io dm_rb_node_st *pstNode, dm_in dm_rb_node_st *pstParent)
{
  pstNode->uParentColor = ((uintptr_t)pstParent) | (pstNode->uParentColor & DM__RB_COLOR_MASK);
  return;
}

static inline void dm__rb_set_color(dm_io dm_rb_node_st *pstNode, dm_in uintptr_t uColor)
{
  pstNode->uParentColor = (pstNode->uParentColor & (~DM__RB_COLOR_MASK)) | uColor;
  return;
}

static void dm__rb_change_child(dm_in dm_rb_node_st *pstOld, dm_io dm_rb_node_st *pstNew,
                                dm_io dm_rb_node_st *pstParent, dm_io dm_rb_root_st *pstRoot)
{
  if (NULL != pstParent)
  {
    if (pstParent->pstLeft == pstOld)
    {
      pstParent->pstLeft = pstNew;
    }
    else
    {
      pstParent->pstRight = pstNew;
    }
  }
  else
  {
    pstRoot->pstNode = pstNew;
  }
  return;
}

static void dm__rb_rotate_left(dm_io dm_rb_node_st *pstNode, dm_io dm_rb_root_st *pstRoot)
{
  dm_rb_node_st *pstRight = pstNode->pstRight;
  dm_rb_node_st *pstParent = dm__rb_parent(pstNode);

  pstNode->pstRight = pstRight->pstLeft;
  if (NULL != pstRight->pstLeft)
  {
    dm__rb_set_parent(pstRight->pstLeft, pstNode);
  }
  pstRight->pstLeft = pstNode;
  dm__rb_set_parent(pstRight, pstParent);
  dm__rb_change_child(pstNode, pstRight, pstParent, pstRoot);
  dm__rb_set_parent(pstNode, pstRight);
  return;
}

static void dm__rb_rotate_right(dm_io dm_rb_node_st *pstNode, dm_io dm_rb_root_st *pstRoot)
{
  dm_rb_node_st *pstLeft = pstNode->pstLeft;
  dm_rb_node_st *pstParent = dm__rb_parent(pstNode);

  pstNode->pstLeft = pstLeft->pstRight;
  if (NULL != pstLeft->pstRight)
  {
    dm__rb_set_parent(pstLeft->pstRight, pstNode);
  }
  pstLeft->pstRight = pstNode;
  dm__rb_set_parent(pstLeft, pstParent);
  dm__rb_change_child(pstNode, pstLeft, pstParent, pstRoot);
  dm__rb_set_parent(pstNode, pstLeft);
  return;
}

static void dm__rb_insert_fix_left(dm_io dm_rb_node_st **ppstNode, dm_io dm_rb_node_st *pstParent,
                                   dm_io dm_rb_node_st *pstGParent, dm_io dm_rb_root_st *pstRoot)
{
  dm_rb_node_st *pstUncle = pstGParent->pstRight;

  if (DM_TRUE == dm__rb_is_red(pstUncle))
  {
    dm__rb_set_color(pstUncle, DM__RB_BLACK);
    dm__rb_set_color(pstParent, DM__RB_BLACK);
    dm__rb_set_color(pstGParent, DM__RB_RED);
    *ppstNode = pstGParent;
    return;
  }

  if (pstParent->pstRight == *ppstNode)
  {
    dm_rb_node_st *pstTmp = pstParent;
    dm__rb_rotate_left(pstParent, pstRoot);
    pstParent = *ppstNode;
    *ppstNode = pstTmp;
  }

  dm__rb_set_color(pstParent, DM__RB_BLACK);
  dm__rb_set_color(pstGParent, DM__RB_RED);
  dm__rb_rotate_right(pstGParent, pstRoot);
  return;
}

static void dm__rb_insert_fix_right(dm_io dm_rb_node_st **ppstNode, dm_io dm_rb_node_st *pstParent,
                                    dm_io dm_rb_node_st *pstGParent, dm_io dm_rb_root_st *pstRoot)
{
  dm_rb_node_st *pstUncle = pstGParent->pstLeft;

  if (DM_TRUE == dm__rb_is_red(pstUncle))
  {
    dm__rb_set_color(pstUncle, DM__RB_BLACK);
    dm__rb_set_color(pstParent, DM__RB_BLACK);
    dm__rb_set_color(pstGParent, DM__RB_RED);
    *ppstNode = pstGParent;
    return;
  }

  if (pstParent->pstLeft == *ppstNode)
  {
    dm_rb_node_st *pstTmp = pstParent;
    dm__rb_rotate_right(pstParent, pstRoot);
    pstParent = *ppstNode;
    *ppstNode = pstTmp;
  }

  dm__rb_set_color(pstParent, DM__RB_BLACK);
  dm__rb_set_color(pstGParent, DM__RB_RED);
  dm__rb_rotate_left(pstGParent, pstRoot);
  return;
}

void dm_rb_insert_color(dm_io dm_rb_node_st *pstNode, dm_io dm_rb_root_st *pstRoot)
{
  dm_rb_node_st *pstParent = NULL;

  if ((NULL == pstNode) || (NULL == pstRoot) || (DM_FALSE == dm__rb_ptr_aligned(pstNode)))
  {
    return;
  }

  for (;;)
  {
    dm_rb_node_st *pstGParent = NULL;

    pstParent = dm__rb_parent(pstNode);
    if ((NULL == pstParent) || (DM_TRUE == dm__rb_is_black(pstParent)))
    {
      break;
    }
    pstGParent = dm__rb_parent(pstParent);
    if (NULL == pstGParent)
    {
      break;
    }
    if (pstParent == pstGParent->pstLeft)
    {
      dm__rb_insert_fix_left(&pstNode, pstParent, pstGParent, pstRoot);
    }
    else
    {
      dm__rb_insert_fix_right(&pstNode, pstParent, pstGParent, pstRoot);
    }
  }

  if (NULL != pstRoot->pstNode)
  {
    dm__rb_set_color(pstRoot->pstNode, DM__RB_BLACK);
  }
  return;
}

static bool_t dm__rb_erase_fix_left(dm_io dm_rb_node_st **ppstNode,
                                    dm_io dm_rb_node_st **ppstParent, dm_io dm_rb_root_st *pstRoot)
{
  dm_rb_node_st *pstParent = *ppstParent;
  dm_rb_node_st *pstSib = pstParent->pstRight;

  if (DM_TRUE == dm__rb_is_red(pstSib))
  {
    dm__rb_set_color(pstSib, DM__RB_BLACK);
    dm__rb_set_color(pstParent, DM__RB_RED);
    dm__rb_rotate_left(pstParent, pstRoot);
    pstSib = pstParent->pstRight;
  }

  if (NULL == pstSib)
  {
    *ppstNode = pstParent;
    *ppstParent = dm__rb_parent(pstParent);
    return DM_FALSE;
  }

  if ((DM_TRUE == dm__rb_is_black(pstSib->pstLeft)) &&
      (DM_TRUE == dm__rb_is_black(pstSib->pstRight)))
  {
    dm__rb_set_color(pstSib, DM__RB_RED);
    *ppstNode = pstParent;
    *ppstParent = dm__rb_parent(pstParent);
    return DM_FALSE;
  }

  if (DM_TRUE == dm__rb_is_black(pstSib->pstRight))
  {
    if (NULL != pstSib->pstLeft)
    {
      dm__rb_set_color(pstSib->pstLeft, DM__RB_BLACK);
    }
    dm__rb_set_color(pstSib, DM__RB_RED);
    dm__rb_rotate_right(pstSib, pstRoot);
    pstSib = pstParent->pstRight;
  }

  dm__rb_set_color(pstSib, dm__rb_color(pstParent));
  dm__rb_set_color(pstParent, DM__RB_BLACK);
  if (NULL != pstSib->pstRight)
  {
    dm__rb_set_color(pstSib->pstRight, DM__RB_BLACK);
  }
  dm__rb_rotate_left(pstParent, pstRoot);
  *ppstNode = pstRoot->pstNode;
  return DM_TRUE;
}

static bool_t dm__rb_erase_fix_right(dm_io dm_rb_node_st **ppstNode,
                                     dm_io dm_rb_node_st **ppstParent, dm_io dm_rb_root_st *pstRoot)
{
  dm_rb_node_st *pstParent = *ppstParent;
  dm_rb_node_st *pstSib = pstParent->pstLeft;

  if (DM_TRUE == dm__rb_is_red(pstSib))
  {
    dm__rb_set_color(pstSib, DM__RB_BLACK);
    dm__rb_set_color(pstParent, DM__RB_RED);
    dm__rb_rotate_right(pstParent, pstRoot);
    pstSib = pstParent->pstLeft;
  }

  if (NULL == pstSib)
  {
    *ppstNode = pstParent;
    *ppstParent = dm__rb_parent(pstParent);
    return DM_FALSE;
  }

  if ((DM_TRUE == dm__rb_is_black(pstSib->pstLeft)) &&
      (DM_TRUE == dm__rb_is_black(pstSib->pstRight)))
  {
    dm__rb_set_color(pstSib, DM__RB_RED);
    *ppstNode = pstParent;
    *ppstParent = dm__rb_parent(pstParent);
    return DM_FALSE;
  }

  if (DM_TRUE == dm__rb_is_black(pstSib->pstLeft))
  {
    if (NULL != pstSib->pstRight)
    {
      dm__rb_set_color(pstSib->pstRight, DM__RB_BLACK);
    }
    dm__rb_set_color(pstSib, DM__RB_RED);
    dm__rb_rotate_left(pstSib, pstRoot);
    pstSib = pstParent->pstLeft;
  }

  dm__rb_set_color(pstSib, dm__rb_color(pstParent));
  dm__rb_set_color(pstParent, DM__RB_BLACK);
  if (NULL != pstSib->pstLeft)
  {
    dm__rb_set_color(pstSib->pstLeft, DM__RB_BLACK);
  }
  dm__rb_rotate_right(pstParent, pstRoot);
  *ppstNode = pstRoot->pstNode;
  return DM_TRUE;
}

static void dm__rb_erase_color(dm_io dm_rb_node_st *pstNode, dm_io dm_rb_node_st *pstParent,
                               dm_io dm_rb_root_st *pstRoot)
{
  while ((DM_TRUE == dm__rb_is_black(pstNode)) && (pstNode != pstRoot->pstNode))
  {
    bool_t bDone = DM_FALSE;

    if (NULL == pstParent)
    {
      break;
    }
    if (pstParent->pstLeft == pstNode)
    {
      bDone = dm__rb_erase_fix_left(&pstNode, &pstParent, pstRoot);
    }
    else
    {
      bDone = dm__rb_erase_fix_right(&pstNode, &pstParent, pstRoot);
    }
    if (DM_TRUE == bDone)
    {
      break;
    }
  }
  if (NULL != pstNode)
  {
    dm__rb_set_color(pstNode, DM__RB_BLACK);
  }
  return;
}

static uintptr_t dm__rb_erase_two_children(dm_io dm_rb_node_st *pstNode,
                                           dm_io dm_rb_root_st *pstRoot,
                                           dm_out dm_rb_node_st **ppstChild,
                                           dm_out dm_rb_node_st **ppstFixParent)
{
  dm_rb_node_st *pstSucc = pstNode->pstRight;
  dm_rb_node_st *pstSuccParent = NULL;
  dm_rb_node_st *pstChild = NULL;
  uintptr_t uOrigColor = DM__RB_RED;

  while (NULL != pstSucc->pstLeft)
  {
    pstSucc = pstSucc->pstLeft;
  }

  pstChild = pstSucc->pstRight;
  pstSuccParent = dm__rb_parent(pstSucc);
  uOrigColor = dm__rb_color(pstSucc);

  dm__rb_change_child(pstNode, pstSucc, dm__rb_parent(pstNode), pstRoot);

  if (pstSuccParent == pstNode)
  {
    *ppstFixParent = pstSucc;
  }
  else
  {
    *ppstFixParent = pstSuccParent;
    pstSuccParent->pstLeft = pstChild;
    if (NULL != pstChild)
    {
      dm__rb_set_parent(pstChild, pstSuccParent);
    }
    pstSucc->pstRight = pstNode->pstRight;
    dm__rb_set_parent(pstNode->pstRight, pstSucc);
  }

  pstSucc->uParentColor = pstNode->uParentColor;
  pstSucc->pstLeft = pstNode->pstLeft;
  dm__rb_set_parent(pstNode->pstLeft, pstSucc);

  *ppstChild = pstChild;
  return uOrigColor;
}

void dm_rb_erase(dm_io dm_rb_node_st *pstNode, dm_io dm_rb_root_st *pstRoot)
{
  dm_rb_node_st *pstChild = NULL;
  dm_rb_node_st *pstParent = NULL;
  uintptr_t uOrigColor = DM__RB_RED;

  if ((NULL == pstNode) || (NULL == pstRoot) || (DM_FALSE == dm__rb_ptr_aligned(pstNode)) ||
      DM_RB_EMPTY_NODE(pstNode))
  {
    return;
  }

  if ((NULL != pstNode->pstLeft) && (NULL != pstNode->pstRight))
  {
    uOrigColor = dm__rb_erase_two_children(pstNode, pstRoot, &pstChild, &pstParent);
  }
  else
  {
    pstChild = (NULL == pstNode->pstLeft) ? pstNode->pstRight : pstNode->pstLeft;
    pstParent = dm__rb_parent(pstNode);
    uOrigColor = dm__rb_color(pstNode);

    if (NULL != pstChild)
    {
      dm__rb_set_parent(pstChild, pstParent);
    }
    dm__rb_change_child(pstNode, pstChild, pstParent, pstRoot);
  }

  if (DM__RB_BLACK == uOrigColor)
  {
    dm__rb_erase_color(pstChild, pstParent, pstRoot);
  }
  return;
}

dm_rb_node_st *dm_rb_first(dm_in const dm_rb_root_st *pstRoot)
{
  dm_rb_node_st *pstCur = NULL;

  if (NULL == pstRoot)
  {
    return NULL;
  }
  pstCur = pstRoot->pstNode;
  if (NULL == pstCur)
  {
    return NULL;
  }
  while (NULL != pstCur->pstLeft)
  {
    pstCur = pstCur->pstLeft;
  }
  return pstCur;
}

dm_rb_node_st *dm_rb_last(dm_in const dm_rb_root_st *pstRoot)
{
  dm_rb_node_st *pstCur = NULL;

  if (NULL == pstRoot)
  {
    return NULL;
  }
  pstCur = pstRoot->pstNode;
  if (NULL == pstCur)
  {
    return NULL;
  }
  while (NULL != pstCur->pstRight)
  {
    pstCur = pstCur->pstRight;
  }
  return pstCur;
}

dm_rb_node_st *dm_rb_next(dm_in const dm_rb_node_st *pstNode)
{
  const dm_rb_node_st *pstCur = pstNode;
  dm_rb_node_st *pstParent = NULL;

  if ((NULL == pstCur) || (DM_FALSE == dm__rb_ptr_aligned(pstCur)) || DM_RB_EMPTY_NODE(pstCur))
  {
    return NULL;
  }

  if (NULL != pstCur->pstRight)
  {
    dm_rb_node_st *pstWalk = pstCur->pstRight;
    while (NULL != pstWalk->pstLeft)
    {
      pstWalk = pstWalk->pstLeft;
    }
    return pstWalk;
  }

  pstParent = dm__rb_parent(pstCur);
  while ((NULL != pstParent) && (pstCur == pstParent->pstRight))
  {
    pstCur = pstParent;
    pstParent = dm__rb_parent(pstCur);
  }
  return pstParent;
}

dm_rb_node_st *dm_rb_prev(dm_in const dm_rb_node_st *pstNode)
{
  const dm_rb_node_st *pstCur = pstNode;
  dm_rb_node_st *pstParent = NULL;

  if ((NULL == pstCur) || (DM_FALSE == dm__rb_ptr_aligned(pstCur)) || DM_RB_EMPTY_NODE(pstCur))
  {
    return NULL;
  }

  if (NULL != pstCur->pstLeft)
  {
    dm_rb_node_st *pstWalk = pstCur->pstLeft;
    while (NULL != pstWalk->pstRight)
    {
      pstWalk = pstWalk->pstRight;
    }
    return pstWalk;
  }

  pstParent = dm__rb_parent(pstCur);
  while ((NULL != pstParent) && (pstCur == pstParent->pstLeft))
  {
    pstCur = pstParent;
    pstParent = dm__rb_parent(pstCur);
  }
  return pstParent;
}

void dm_rb_replace_node(dm_io dm_rb_node_st *pstVictim, dm_io dm_rb_node_st *pstNew,
                        dm_io dm_rb_root_st *pstRoot)
{
  dm_rb_node_st *pstParent = NULL;

  if ((NULL == pstVictim) || (NULL == pstNew) || (NULL == pstRoot) ||
      (DM_FALSE == dm__rb_ptr_aligned(pstVictim)) || (DM_FALSE == dm__rb_ptr_aligned(pstNew)) ||
      DM_RB_EMPTY_NODE(pstVictim))
  {
    return;
  }
  if (pstVictim == pstNew)
  {
    return;
  }

  pstParent = dm__rb_parent(pstVictim);
  *pstNew = *pstVictim;
  dm__rb_change_child(pstVictim, pstNew, pstParent, pstRoot);

  if (NULL != pstNew->pstLeft)
  {
    dm__rb_set_parent(pstNew->pstLeft, pstNew);
  }
  if (NULL != pstNew->pstRight)
  {
    dm__rb_set_parent(pstNew->pstRight, pstNew);
  }
  return;
}
