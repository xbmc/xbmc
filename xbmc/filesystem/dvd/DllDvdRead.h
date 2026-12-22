/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DynamicDll.h"

#include <dvdread/dvd_reader.h>
#include <dvdread/ifo_types.h>

class DllDvdReadInterface
{
public:
  virtual ~DllDvdReadInterface() = default;
  virtual dvd_reader_t* DVDOpen2(void* priv, const dvd_logger_cb* logger, const char* path) = 0;
  virtual dvd_reader_t* DVDOpenStream2(void* priv,
                                       const dvd_logger_cb* logger,
                                       dvd_reader_stream_cb* stream) = 0;
  virtual void DVDClose(dvd_reader_t* reader) = 0;
  virtual ifo_handle_t* ifoOpen(dvd_reader_t* reader, int title) = 0;
  virtual ifo_handle_t* ifoOpenVMGI(dvd_reader_t* reader) = 0;
  virtual ifo_handle_t* ifoOpenVTSI(dvd_reader_t* reader, int title) = 0;
  virtual int ifoRead_TT_SRPT(ifo_handle_t* ifo) = 0;
  virtual int ifoRead_VTS_PTT_SRPT(ifo_handle_t* ifo) = 0;
  virtual int ifoRead_PGCIT(ifo_handle_t* ifo) = 0;
  virtual int ifoRead_VTS_TMAPT(ifo_handle_t* ifo) = 0;
  virtual int ifoRead_TITLE_VOBU_ADMAP(ifo_handle_t* ifo) = 0;
  virtual void ifoClose(ifo_handle_t* ifo) = 0;
};

/*!
 \brief The part of libdvdread's api that reads a disc's information files.

 libdvdread is linked into the dvdnav library. A library that does not export it fails to load
 here alone, so playback through DllDvdNav is not affected.
 */
class DllDvdRead : public DllDynamic, DllDvdReadInterface
{
  DECLARE_DLL_WRAPPER(DllDvdRead, DLL_PATH_LIBDVDNAV)

  DEFINE_METHOD3(dvd_reader_t*, DVDOpen2, (void* p1, const dvd_logger_cb* p2, const char* p3))
  DEFINE_METHOD3(dvd_reader_t*,
                 DVDOpenStream2,
                 (void* p1, const dvd_logger_cb* p2, dvd_reader_stream_cb* p3))
  DEFINE_METHOD1(void, DVDClose, (dvd_reader_t * p1))
  DEFINE_METHOD2(ifo_handle_t*, ifoOpen, (dvd_reader_t * p1, int p2))
  DEFINE_METHOD1(ifo_handle_t*, ifoOpenVMGI, (dvd_reader_t * p1))
  DEFINE_METHOD2(ifo_handle_t*, ifoOpenVTSI, (dvd_reader_t * p1, int p2))
  DEFINE_METHOD1(int, ifoRead_TT_SRPT, (ifo_handle_t * p1))
  DEFINE_METHOD1(int, ifoRead_VTS_PTT_SRPT, (ifo_handle_t * p1))
  DEFINE_METHOD1(int, ifoRead_PGCIT, (ifo_handle_t * p1))
  DEFINE_METHOD1(int, ifoRead_VTS_TMAPT, (ifo_handle_t * p1))
  DEFINE_METHOD1(int, ifoRead_TITLE_VOBU_ADMAP, (ifo_handle_t * p1))
  DEFINE_METHOD1(void, ifoClose, (ifo_handle_t * p1))
  BEGIN_METHOD_RESOLVE()
  RESOLVE_METHOD(DVDOpen2)
  RESOLVE_METHOD(DVDOpenStream2)
  RESOLVE_METHOD(DVDClose)
  RESOLVE_METHOD(ifoOpen)
  RESOLVE_METHOD(ifoOpenVMGI)
  RESOLVE_METHOD(ifoOpenVTSI)
  RESOLVE_METHOD(ifoRead_TT_SRPT)
  RESOLVE_METHOD(ifoRead_VTS_PTT_SRPT)
  RESOLVE_METHOD(ifoRead_PGCIT)
  RESOLVE_METHOD(ifoRead_VTS_TMAPT)
  RESOLVE_METHOD(ifoRead_TITLE_VOBU_ADMAP)
  RESOLVE_METHOD(ifoClose)
  END_METHOD_RESOLVE()
};
