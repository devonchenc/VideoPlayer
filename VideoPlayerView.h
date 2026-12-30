#pragma once

enum class PlaybackState
{
	Playing,
	Paused,
	Stopped
};

class CVideoPlayerView : public CView
{
protected:
	CVideoPlayerView() noexcept;
	DECLARE_DYNCREATE(CVideoPlayerView)

public:
	CVideoPlayerDoc* GetDocument() const;

public:

public:
	virtual void OnDraw(CDC* pDC);
	virtual BOOL PreCreateWindow(CREATESTRUCT& cs);
protected:

public:
	virtual ~CVideoPlayerView();
#ifdef _DEBUG
	virtual void AssertValid() const;
	virtual void Dump(CDumpContext& dc) const;
#endif

protected:

protected:
	afx_msg int OnCreate(LPCREATESTRUCT lpCreateStruct);
	afx_msg void OnSize(UINT nType, int cx, int cy);
	afx_msg void OnKeyDown(UINT nChar, UINT nRepCnt, UINT nFlags);
	afx_msg void OnButtonPlay();
	afx_msg void OnButtonPause();
	afx_msg void OnButtonStop();
	afx_msg void OnPlaybackspeed50x();
	afx_msg void OnPlaybackspeed20x();
	afx_msg void OnPlaybackspeed10x();
	afx_msg void OnPlaybackspeed5x();
	afx_msg void OnPlaybackspeed2x();
	afx_msg void OnPlaybackspeedNormal();
	afx_msg void OnPlaybackspeed1();
	afx_msg void OnPlaybackspeed2();
	afx_msg void OnPlaybackspeed3();
	afx_msg void OnPlaybackspeed4();
	afx_msg void OnPlaybackspeed5();
	DECLARE_MESSAGE_MAP()

private:
	long m_playerInstance{ 0 };
	PlaybackState m_playbackState{ PlaybackState::Stopped };
};

#ifndef _DEBUG  // debug version in VideoPlayerView.cpp
inline CVideoPlayerDoc* CVideoPlayerView::GetDocument() const
   { return reinterpret_cast<CVideoPlayerDoc*>(m_pDocument); }
#endif
