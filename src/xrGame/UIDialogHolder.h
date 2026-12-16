#pragma once
#include "../xrEngine/dedicated_server_only.h"
#include "../xrEngine/no_single.h"

class CUIDialogWnd;
class CUIWindow;

class dlgItem
{
public:
	dlgItem(CUIWindow* pWnd);
	CUIWindow* wnd;
	bool enabled;
	bool operator <(const dlgItem& itm) const;
};

class recvItem
{
public:
	enum
	{
		eCrosshair = (1 << 0),
		eIndicators = (1 << 1)
	};

	recvItem(CUIDialogWnd*);
	CUIDialogWnd* m_item;
	Flags8 m_flags;
};

class PROTECT_API CDialogHolder : public pureFrame
{
	//dialogs
	xr_vector<recvItem> m_input_receivers;
	xr_vector<dlgItem> m_dialogsToRender;
	xr_vector<dlgItem> m_dialogsToRender_new;
	bool m_b_in_update;

	void StartMenu(CUIDialogWnd* pDialog, bool bDoHideIndicators);
	void StopMenu(CUIDialogWnd* pDialog);
	void SetMainInputReceiver(CUIDialogWnd* ir, bool _find_remove);
protected:
	void DoRenderDialogs(CUIWindow* skip = NULL);
	// The HUD pieces of the dialogs DoRenderDialogs draws as HUD (no cursor)
	// on the magnified VR HUD (CUIWindow::CollectHudPieces).
	void CollectHudDialogPieces(xr_vector<CUIWindow*>& out);
	void CleanInternals();
public:
	CDialogHolder();
	virtual ~CDialogHolder();

	//dialogs
	void OnExternalHideIndicators();
	CUIDialogWnd* TopInputReceiver();
	void AddDialogToRender(CUIWindow* pDialog);
	void RemoveDialogToRender(CUIWindow* pDialog);
	virtual void _BCL OnFrame();
	virtual bool UseIndicators() { return true; }

	// A dialog destroyed while still shown (e.g. a script window collected
	// with its holder alive) is dropped without being touched again.
	void ForgetDialog(CUIDialogWnd* pDialog);
	static bool IsAlive(const CDialogHolder* holder);
	// Counts every change of any holder's input receivers (a dialog opened,
	// closed or replaced), so input sampled for one dialog is never given to
	// the next, even one that reuses its address (the VR pointer's deferred
	// clicks).
	static u32 InputReceiversGeneration();

	virtual void StartDialog(CUIDialogWnd* pDialog, bool bDoHideIndicators);
	virtual void StopDialog(CUIDialogWnd* pDialog);
	virtual bool IgnorePause() { return false; }

	virtual bool IR_UIOnKeyboardPress(int dik);
	virtual bool IR_UIOnKeyboardRelease(int dik);
	virtual bool IR_UIOnMouseMove(int dx, int dy);
	virtual bool IR_UIOnMouseWheel(int direction);
	virtual bool IR_UIOnKeyboardHold(int dik);
};
