// SPDX-License-Identifier: Apache-2.0
use crate::{wll_status, wll_status_str, WLL_OK};
use core::error::Error;
use core::ffi::CStr;
use core::fmt;

/// Native error code. Display uses the codec's static error message.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct WebpError(pub wll_status);

pub(super) fn check(status: wll_status) -> Result<(), WebpError> {
    if status == WLL_OK {
        Ok(())
    } else {
        Err(WebpError(status))
    }
}

impl fmt::Display for WebpError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        // SAFETY: The library returns static text for every status.
        let text = unsafe { CStr::from_ptr(wll_status_str(self.0)) };
        f.write_str(&text.to_string_lossy())
    }
}

impl Error for WebpError {}
